#include "vi/gpu/uma_allocator.h"

#include <immintrin.h>

#include <cstring>
#include <stdexcept>

#include "vi/gpu/device.h"

namespace vi::gpu {

const char* to_string(UmaStrategy s) {
  switch (s) {
    case UmaStrategy::GpuUploadHeap: return "gpu_upload_heap";
    case UmaStrategy::CustomHeapL0: return "custom_heap_l0";
    case UmaStrategy::ClassicStaging: return "classic_staging";
  }
  return "?";
}

UmaStrategy choose_uma_strategy(const MemoryArchitecture& arch) {
  if (arch.gpu_upload_heap) return UmaStrategy::GpuUploadHeap;
  if (arch.uma) return UmaStrategy::CustomHeapL0;
  return UmaStrategy::ClassicStaging;
}

UmaAllocator::UmaAllocator(ID3D12Device* device, const MemoryArchitecture& arch)
    : device_(device), arch_(arch), strategy_(choose_uma_strategy(arch)) {}

UmaAllocator::UmaAllocator(ID3D12Device* device, const MemoryArchitecture& arch, UmaStrategy forced)
    : device_(device), arch_(arch), strategy_(forced) {
  if (forced == UmaStrategy::GpuUploadHeap && !arch.gpu_upload_heap)
    throw GpuError("UmaStrategy::GpuUploadHeap forced but GPUUploadHeapSupported is FALSE", E_INVALIDARG);
  if (forced == UmaStrategy::CustomHeapL0 && !arch.uma)
    throw GpuError("UmaStrategy::CustomHeapL0 forced on a non-UMA adapter (L0 would be system memory over the bus)",
                   E_INVALIDARG);
}

D3D12_HEAP_PROPERTIES UmaAllocator::cpu_write_heap() const {
  switch (strategy_) {
    case UmaStrategy::GpuUploadHeap:
      return heap_properties(D3D12_HEAP_TYPE_GPU_UPLOAD);
    case UmaStrategy::CustomHeapL0: {
      D3D12_HEAP_PROPERTIES p{};
      p.Type = D3D12_HEAP_TYPE_CUSTOM;
      // !CacheCoherentUMA (this machine): the GPU does not snoop CPU caches for these pages, so CPU stores
      // must bypass the cache hierarchy -> WRITE_COMBINE. With coherent UMA, cached WRITE_BACK pages are
      // both correct and faster for the CPU.
      p.CPUPageProperty =
          arch_.cache_coherent_uma ? D3D12_CPU_PAGE_PROPERTY_WRITE_BACK : D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE;
      // On UMA, L0 is the only (system) memory pool and it is GPU-local: no copy is ever needed.
      p.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
      p.CreationNodeMask = 0;
      p.VisibleNodeMask = 0;
      return p;
    }
    case UmaStrategy::ClassicStaging:
      break;
  }
  return heap_properties(D3D12_HEAP_TYPE_UPLOAD);
}

bool UmaAllocator::cpu_write_is_write_combined() const {
  // Only a cache-coherent UMA gives write-back CPU mappings for CPU->GPU memory; treat everything else
  // (GPU upload heaps, UPLOAD heaps, non-coherent custom L0) as write-combined / write-only.
  return !(arch_.uma && arch_.cache_coherent_uma);
}

Buffer UmaAllocator::create_buffer(uint64_t size, BufferUsage usage, D3D12_RESOURCE_FLAGS flags,
                                   const wchar_t* name) const {
  if (size == 0) throw GpuError("UmaAllocator::create_buffer: size 0", E_INVALIDARG);
  Buffer b;
  b.size = size;
  D3D12_HEAP_PROPERTIES heap{};
  switch (usage) {
    case BufferUsage::GpuOnly:
      heap = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
      b.initial_state = D3D12_RESOURCE_STATE_COMMON;
      break;
    case BufferUsage::CpuWriteGpuRead:
      heap = cpu_write_heap();
      if (heap.Type == D3D12_HEAP_TYPE_UPLOAD) {
        // UPLOAD heap resources are fixed in GENERIC_READ and may not be UAVs.
        if (flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
          throw GpuError("UPLOAD heap buffers cannot be UAVs (ClassicStaging strategy)", E_INVALIDARG);
        b.initial_state = D3D12_RESOURCE_STATE_GENERIC_READ;
      } else {
        // GPU_UPLOAD / CUSTOM: start in COMMON; buffers are implicitly promoted on first GPU use and decay
        // back to COMMON at the end of each ExecuteCommandLists.
        b.initial_state = D3D12_RESOURCE_STATE_COMMON;
      }
      b.write_combined = cpu_write_is_write_combined();
      break;
    case BufferUsage::Readback:
      heap = heap_properties(D3D12_HEAP_TYPE_READBACK);
      b.initial_state = D3D12_RESOURCE_STATE_COPY_DEST;  // required for READBACK heaps
      break;
  }
  b.heap_type = heap.Type;
  b.resource = vi::gpu::create_buffer(device_.Get(), size, heap, b.initial_state, flags, name);
  b.gpu_va = b.resource->GetGPUVirtualAddress();

  if (usage == BufferUsage::CpuWriteGpuRead) {
    // Empty read range: we promise never to read these (write-combined) pages on the CPU.
    const D3D12_RANGE no_read{0, 0};
    void* p = nullptr;
    VI_GPU_CHECK(b.resource->Map(0, &no_read, &p));
    b.cpu = static_cast<std::byte*>(p);
  } else if (usage == BufferUsage::Readback) {
    // Persistently mapped; CPU reads are only valid after the fence of the writing copy completed.
    void* p = nullptr;
    VI_GPU_CHECK(b.resource->Map(0, nullptr, &p));
    b.cpu = static_cast<std::byte*>(p);
  }
  return b;
}

StreamingBuffer UmaAllocator::create_streaming_buffer(uint64_t size, D3D12_RESOURCE_FLAGS gpu_flags,
                                                      const wchar_t* name) const {
  StreamingBuffer sb;
  if (strategy_ == UmaStrategy::ClassicStaging) {
    sb.staging_ = create_buffer(size, BufferUsage::CpuWriteGpuRead, D3D12_RESOURCE_FLAG_NONE, L"vi.streaming_staging");
    sb.gpu_ = create_buffer(size, BufferUsage::GpuOnly, gpu_flags, name);
  } else {
    // Zero-copy: the GPU reads exactly the pages the CPU wrote.
    sb.gpu_ = create_buffer(size, BufferUsage::CpuWriteGpuRead, gpu_flags, name);
  }
  return sb;
}

void StreamingBuffer::write(uint64_t offset, std::span<const std::byte> data) {
  std::byte* dst = cpu_ptr();
  if (!dst) throw std::logic_error("StreamingBuffer::write on an empty buffer");
  if (offset > size() || data.size() > size() - offset) throw std::out_of_range("StreamingBuffer::write out of range");
  std::memcpy(dst + offset, data.data(), data.size());
  _mm_sfence();  // drain WC buffers: stores globally visible before the consuming submission
}

void StreamingBuffer::record_upload(ID3D12GraphicsCommandList* cl, D3D12_RESOURCE_STATES after) const {
  if (zero_copy()) return;
  // gpu_ is in COMMON: CopyBufferRegion implicitly promotes it to COPY_DEST for the rest of this list.
  cl->CopyBufferRegion(gpu_.resource.Get(), 0, staging_.resource.Get(), 0, gpu_.size);
  transition(cl, gpu_.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, after);
}

vi::json::Value UmaAllocator::describe() const {
  vi::json::Value v;
  v["strategy"] = to_string(strategy_);
  const char* reason = "";
  switch (strategy_) {
    case UmaStrategy::GpuUploadHeap:
      reason = "D3D12_OPTIONS16.GPUUploadHeapSupported: CPU-written/GPU-read buffers live in "
               "D3D12_HEAP_TYPE_GPU_UPLOAD (CPU-visible, GPU-preferred pool); no staging copy";
      break;
    case UmaStrategy::CustomHeapL0:
      reason = arch_.cache_coherent_uma
                   ? "UMA + CacheCoherentUMA: CUSTOM heap, MEMORY_POOL_L0, CPU_PAGE_PROPERTY_WRITE_BACK; zero-copy"
                   : "UMA without cache coherency: CUSTOM heap, MEMORY_POOL_L0, CPU_PAGE_PROPERTY_WRITE_COMBINE; "
                     "zero-copy, CPU write-only";
      break;
    case UmaStrategy::ClassicStaging:
      reason = "not UMA: UPLOAD staging buffer + CopyBufferRegion into a DEFAULT buffer";
      break;
  }
  v["reason"] = reason;
  v["uma"] = arch_.uma;
  v["cache_coherent_uma"] = arch_.cache_coherent_uma;
  v["gpu_upload_heap_supported"] = arch_.gpu_upload_heap;
  const D3D12_HEAP_PROPERTIES h = cpu_write_heap();
  v["cpu_write_heap_type"] = static_cast<int>(h.Type);
  v["cpu_write_combined"] = cpu_write_is_write_combined();
  v["zero_copy"] = strategy_ != UmaStrategy::ClassicStaging;
  if (cpu_write_is_write_combined())
    v["cpu_access_rule"] = "write-only: never read CPU-write mappings (uncached WC); use readback heaps for CPU reads";
  return v;
}

// ---------------------------------------------------------------------------------------------------
// LinearRing
// ---------------------------------------------------------------------------------------------------
LinearRing::LinearRing(uint64_t capacity, uint32_t max_frames_in_flight)
    : capacity_(capacity), max_frames_(max_frames_in_flight) {
  if (capacity == 0) throw std::invalid_argument("LinearRing: capacity must be > 0");
  if (max_frames_in_flight == 0) throw std::invalid_argument("LinearRing: max_frames_in_flight must be > 0");
}

std::optional<uint64_t> LinearRing::allocate(uint64_t size, uint64_t alignment) {
  if (size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0 || size > capacity_) return std::nullopt;
  if (used_ == capacity_) return std::nullopt;
  if (used_ == 0) head_ = tail_ = 0;  // everything free (pending frames hold 0 bytes): restart, no waste

  auto align_up = [alignment](uint64_t x) { return (x + alignment - 1) & ~(alignment - 1); };
  auto take = [this](uint64_t bytes, uint64_t new_head) {
    used_ += bytes;
    open_bytes_ += bytes;
    head_ = new_head == capacity_ ? 0 : new_head;
  };

  const uint64_t aligned = align_up(head_);  // head_ < capacity_, so no overflow for sane capacities
  if (head_ >= tail_) {
    // Free space: [head_, capacity_) and [0, tail_).
    if (aligned <= capacity_ && size <= capacity_ - aligned) {
      take((aligned - head_) + size, aligned + size);
      return aligned;
    }
    // Wrap: the tail end [head_, capacity_) is wasted (charged to this frame); offset 0 is always aligned.
    if (size <= tail_) {
      take((capacity_ - head_) + size, size);
      return 0;
    }
    return std::nullopt;
  }
  // Wrapped: free space is [head_, tail_).
  if (aligned <= tail_ && size <= tail_ - aligned) {
    take((aligned - head_) + size, aligned + size);
    return aligned;
  }
  return std::nullopt;
}

void LinearRing::end_frame(uint64_t fence_value) {
  if (!frames_.empty() && fence_value < frames_.back().fence)
    throw std::invalid_argument("LinearRing::end_frame: fence values must be non-decreasing");
  if (frames_.size() >= max_frames_)
    throw std::logic_error("LinearRing::end_frame: too many frames in flight (reclaim/begin_frame first)");
  frames_.push_back({fence_value, open_bytes_});
  open_bytes_ = 0;
}

uint32_t LinearRing::reclaim(uint64_t completed_fence_value) {
  uint32_t n = 0;
  while (!frames_.empty() && frames_.front().fence <= completed_fence_value) {
    const Frame& f = frames_.front();
    // Frames own contiguous (mod capacity) byte runs in submission order, so the tail advances by the
    // frame's consumption, including alignment padding and wrap waste.
    tail_ = (tail_ + f.bytes) % capacity_;
    used_ -= f.bytes;
    frames_.pop_front();
    ++n;
  }
  return n;
}

// ---------------------------------------------------------------------------------------------------
// FrameRing
// ---------------------------------------------------------------------------------------------------
FrameRing::FrameRing(const UmaAllocator& alloc, uint64_t capacity, uint32_t frames_in_flight, const wchar_t* name)
    : buffer_(alloc.create_buffer(capacity, BufferUsage::CpuWriteGpuRead, D3D12_RESOURCE_FLAG_NONE, name)),
      ring_(capacity, frames_in_flight) {}

void FrameRing::begin_frame(CommandQueue& queue) {
  ring_.reclaim(queue.completed_value());
  while (ring_.frames_in_flight() >= ring_.max_frames_in_flight()) {
    queue.wait(ring_.oldest_pending_fence());
    ring_.reclaim(queue.completed_value());
  }
}

std::optional<FrameRing::Allocation> FrameRing::allocate(uint64_t size, uint64_t alignment) {
  const std::optional<uint64_t> off = ring_.allocate(size, alignment);
  if (!off) return std::nullopt;
  Allocation a;
  a.offset = *off;
  a.size = size;
  a.cpu = buffer_.cpu + *off;
  a.gpu = buffer_.gpu_va + *off;
  return a;
}

std::optional<FrameRing::Allocation> FrameRing::push(std::span<const std::byte> data, uint64_t alignment) {
  std::optional<Allocation> a = allocate(data.size(), alignment);
  if (!a) return std::nullopt;
  std::memcpy(a->cpu, data.data(), data.size());
  _mm_sfence();
  return a;
}

}  // namespace vi::gpu
