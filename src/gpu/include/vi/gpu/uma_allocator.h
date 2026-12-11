#pragma once
// Zero-copy-aware buffer allocation for a UMA iGPU (Arc 140V shares LPDDR5X-8533 with the CPU).
//
// Strategy (chosen from caps, see choose_uma_strategy):
//   GpuUploadHeap  - OPTIONS16.GPUUploadHeapSupported: D3D12_HEAP_TYPE_GPU_UPLOAD. CPU-visible memory in
//                    the GPU's preferred pool; CPU writes once, GPU reads in place. No staging copy.
//   CustomHeapL0   - UMA without GPU upload heaps: D3D12_HEAP_TYPE_CUSTOM, MEMORY_POOL_L0 (the only pool
//                    on UMA = system RAM), CPU page property WRITE_COMBINE when !CacheCoherentUMA,
//                    WRITE_BACK when the CPU caches are coherent with the GPU. Also zero-copy.
//   ClassicStaging - discrete-style: CPU writes an UPLOAD buffer, GPU copies into a DEFAULT buffer.
//
// Why write-combined on this machine: D3D12_FEATURE_ARCHITECTURE1 reports UMA=TRUE but
// CacheCoherentUMA=FALSE on Lunar Lake/Xe2-LPG, i.e. GPU accesses do not snoop CPU caches for these pages.
// The CPU mapping must therefore be uncached-for-reads/write-combined so CPU stores reach DRAM (after a
// WC flush) where the GPU can see them. Consequences that every caller must respect:
//   * NEVER read from CPU pointers into these buffers (WC reads are uncached, so they are slow, and they
//     return DRAM contents, not any cached copy). Map() is called with an empty read range.
//   * Write sequentially, whole 64-byte lines where possible, and do not write the same bytes twice.
//   * For data the CPU must read back, use readback (WRITE_BACK cached) memory, never these buffers.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>

#include "vi/core/json.h"
#include "vi/gpu/caps.h"
#include "vi/gpu/d3d12_common.h"

namespace vi::gpu {

class CommandQueue;

enum class UmaStrategy : uint8_t { GpuUploadHeap, CustomHeapL0, ClassicStaging };

const char* to_string(UmaStrategy s);
UmaStrategy choose_uma_strategy(const MemoryArchitecture& arch);

enum class BufferUsage : uint8_t {
  GpuOnly,        // DEFAULT heap: GPU read/write, no CPU access (on UMA still system RAM, GPU-optimal)
  CpuWriteGpuRead,// persistent CPU-written, GPU-read data; placement depends on UmaStrategy
  Readback,       // READBACK heap: GPU copy destination, CPU reads through WRITE_BACK (cached) pages
};

struct Buffer {
  ComPtr<ID3D12Resource> resource;
  uint64_t size = 0;
  D3D12_GPU_VIRTUAL_ADDRESS gpu_va = 0;
  // Persistent CPU mapping (nullptr for GpuOnly). For CpuWriteGpuRead it is WRITE-ONLY (see above).
  std::byte* cpu = nullptr;
  bool write_combined = false;
  D3D12_HEAP_TYPE heap_type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_COMMON;

  explicit operator bool() const { return resource != nullptr; }
};

// CPU-written / GPU-read buffer with strategy-independent usage:
//   write(...) into cpu_ptr(), then record_upload(cl) before the GPU consumes gpu_resource().
// Zero-copy strategies: one resource, record_upload is a no-op. Classic: staging UPLOAD + DEFAULT copy.
class StreamingBuffer {
 public:
  StreamingBuffer() = default;
  std::byte* cpu_ptr() const { return staging_.cpu ? staging_.cpu : gpu_.cpu; }
  ID3D12Resource* gpu_resource() const { return gpu_.resource.Get(); }
  D3D12_GPU_VIRTUAL_ADDRESS gpu_va() const { return gpu_.gpu_va; }
  uint64_t size() const { return gpu_.size; }
  bool zero_copy() const { return staging_.resource == nullptr; }
  // Copies `data` into the WC mapping at `offset` (bounds-checked; throws std::out_of_range).
  void write(uint64_t offset, std::span<const std::byte> data);
  // Classic: CopyBufferRegion staging->gpu (gpu buffer must be in COMMON; it is promoted to COPY_DEST and
  // then explicitly transitioned to `after`). Zero-copy: no-op.
  void record_upload(ID3D12GraphicsCommandList* cl,
                     D3D12_RESOURCE_STATES after = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) const;
  // State the gpu resource is in after record_upload (COMMON for zero-copy: implicit promotion on use).
  D3D12_RESOURCE_STATES state_after_upload(D3D12_RESOURCE_STATES requested) const {
    return zero_copy() ? D3D12_RESOURCE_STATE_COMMON : requested;
  }

 private:
  friend class UmaAllocator;
  Buffer gpu_;      // what the GPU binds (zero-copy: also CPU-mapped)
  Buffer staging_;  // classic only
};

class UmaAllocator {
 public:
  UmaAllocator(ID3D12Device* device, const MemoryArchitecture& arch);
  // Forces a strategy (tests exercise every path). Throws GpuError if the strategy is impossible on this
  // device (GpuUploadHeap without support, CustomHeapL0 on a non-UMA adapter).
  UmaAllocator(ID3D12Device* device, const MemoryArchitecture& arch, UmaStrategy forced);

  UmaStrategy strategy() const { return strategy_; }
  const MemoryArchitecture& arch() const { return arch_; }
  ID3D12Device* device() const { return device_.Get(); }

  // Heap properties used for persistent CPU-write/GPU-read memory under the current strategy.
  D3D12_HEAP_PROPERTIES cpu_write_heap() const;
  bool cpu_write_is_write_combined() const;

  Buffer create_buffer(uint64_t size, BufferUsage usage, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE,
                       const wchar_t* name = nullptr) const;
  StreamingBuffer create_streaming_buffer(uint64_t size, D3D12_RESOURCE_FLAGS gpu_flags = D3D12_RESOURCE_FLAG_NONE,
                                          const wchar_t* name = nullptr) const;

  // Machine-readable description of the strategy and the reasoning behind it.
  vi::json::Value describe() const;

 private:
  ComPtr<ID3D12Device> device_;
  MemoryArchitecture arch_;
  UmaStrategy strategy_;
};

// ---- per-frame linear ring (offset math only; no GPU objects -> unit-testable) -------------------------
// Allocations are carved linearly from a circular byte range. Each frame's allocations are sealed with
// the fence value signaled after the frame's GPU work (end_frame); reclaim(completed) releases every
// sealed frame whose fence the GPU has passed, in submission order. Padding and the wasted tail at wrap
// time are charged to the frame that caused them, so used() returns to 0 when all frames are reclaimed.
class LinearRing {
 public:
  LinearRing(uint64_t capacity, uint32_t max_frames_in_flight);

  // Returns the offset, or nullopt if the ring is (temporarily) full. alignment must be a power of 2.
  std::optional<uint64_t> allocate(uint64_t size, uint64_t alignment);
  // Seals all allocations since the previous end_frame with `fence_value` (must be non-decreasing).
  void end_frame(uint64_t fence_value);
  // Frees all sealed frames with fence <= completed_fence_value. Returns number of frames released.
  uint32_t reclaim(uint64_t completed_fence_value);

  uint64_t capacity() const { return capacity_; }
  uint64_t used() const { return used_; }
  uint32_t frames_in_flight() const { return static_cast<uint32_t>(frames_.size()); }
  uint32_t max_frames_in_flight() const { return max_frames_; }
  // Fence value of the oldest sealed, unreclaimed frame (0 if none).
  uint64_t oldest_pending_fence() const { return frames_.empty() ? 0 : frames_.front().fence; }

 private:
  struct Frame {
    uint64_t fence;
    uint64_t bytes;  // bytes consumed by the frame (allocations + padding + wrap waste)
  };
  uint64_t capacity_;
  uint32_t max_frames_;
  uint64_t head_ = 0;  // next free byte
  uint64_t tail_ = 0;  // first byte still owned by an unreclaimed frame
  uint64_t used_ = 0;
  uint64_t open_bytes_ = 0;  // bytes consumed by the open (unsealed) frame
  std::deque<Frame> frames_;
};

// GPU-backed ring for dynamic constants/vertices, N frames in flight. Memory comes from the allocator's
// CPU-write heap (GPU_UPLOAD / custom L0 WC / UPLOAD); allocations are 256-byte aligned by default
// (D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT) so any allocation can be bound as a root CBV.
class FrameRing {
 public:
  struct Allocation {
    std::byte* cpu = nullptr;  // write-only (WC)
    D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
  };

  FrameRing(const UmaAllocator& alloc, uint64_t capacity, uint32_t frames_in_flight,
            const wchar_t* name = L"vi.frame_ring");

  // Starts a frame: if max frames are already in flight, CPU-waits (fence) for the oldest one, then
  // reclaims everything the GPU has finished.
  void begin_frame(CommandQueue& queue);
  std::optional<Allocation> allocate(uint64_t size,
                                     uint64_t alignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
  // allocate + copy (+ sfence so the WC stores are globally visible before the consuming submission).
  std::optional<Allocation> push(std::span<const std::byte> data,
                                 uint64_t alignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
  // Seals the frame with the fence value signaled after its submission.
  void end_frame(uint64_t fence_value) { ring_.end_frame(fence_value); }
  uint32_t reclaim(uint64_t completed) { return ring_.reclaim(completed); }

  const LinearRing& ring() const { return ring_; }
  ID3D12Resource* resource() const { return buffer_.resource.Get(); }
  D3D12_RESOURCE_STATES resource_state() const { return buffer_.initial_state; }

 private:
  Buffer buffer_;
  LinearRing ring_;
};

}  // namespace vi::gpu
