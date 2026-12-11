// UMA allocator: compute round-trips through every applicable strategy (exact verification), GPU-upload-heap
// zero-copy CPU-write -> GPU-read, ring allocator logic and GPU reuse after fence.
#include <algorithm>
#include <array>
#include <bit>
#include <immintrin.h>
#include <memory>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "gpu_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/gpu/caps.h"
#include "vi/gpu/kernels.h"
#include "vi/gpu/uma_allocator.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::gpu;
using namespace vi::gpu::test;

namespace {

uint32_t pattern(uint32_t i, uint32_t salt) { return (i * 2246822519u) ^ (salt * 3266489917u) ^ 0x9E3779B9u; }

std::vector<uint32_t> to_u32(const std::vector<std::byte>& b) {
  std::vector<uint32_t> v(b.size() / 4);
  std::memcpy(v.data(), b.data(), v.size() * 4);
  return v;
}

std::vector<UmaStrategy> applicable_strategies(const MemoryArchitecture& m) {
  std::vector<UmaStrategy> s;
  if (m.gpu_upload_heap) s.push_back(UmaStrategy::GpuUploadHeap);
  if (m.uma) s.push_back(UmaStrategy::CustomHeapL0);
  s.push_back(UmaStrategy::ClassicStaging);
  return s;
}

// Mirrors the LinearRing contract with explicit interval bookkeeping for the randomized test.
struct Live {
  uint64_t off, size, frame;
};

}  // namespace

// ---------------------------------------------------------------------------------------------------
// LinearRing: pure offset logic (no GPU)
// ---------------------------------------------------------------------------------------------------
VI_TEST(ring_alignment_and_basic) {
  LinearRing r(4096, 3);
  VI_CHECK_EQ(r.allocate(100, 256).value_or(~0ull), 0ull);
  VI_CHECK_EQ(r.allocate(10, 256).value_or(~0ull), 256ull);
  VI_CHECK_EQ(r.used(), 266ull);
  VI_CHECK_EQ(r.allocate(1, 1).value_or(~0ull), 266ull);
  VI_CHECK(!r.allocate(0, 256).has_value());     // zero size rejected
  VI_CHECK(!r.allocate(16, 100).has_value());    // non power-of-two alignment rejected
  VI_CHECK(!r.allocate(8192, 256).has_value());  // larger than capacity
}

VI_TEST(ring_full_reclaim_reuse) {
  LinearRing r(1024, 2);
  VI_CHECK_EQ(r.allocate(512, 256).value_or(~0ull), 0ull);
  VI_CHECK_EQ(r.allocate(256, 256).value_or(~0ull), 512ull);
  r.end_frame(1);
  VI_CHECK(!r.allocate(512, 256).has_value());  // only [768,1024) free
  VI_CHECK_EQ(r.allocate(256, 256).value_or(~0ull), 768ull);
  r.end_frame(2);
  VI_CHECK_EQ(r.used(), 1024ull);
  VI_CHECK(!r.allocate(1, 1).has_value());  // full
  bool threw = false;
  try {
    r.end_frame(3);  // 2 frames already in flight
  } catch (const std::logic_error&) {
    threw = true;
  }
  VI_CHECK(threw);
  VI_CHECK_EQ(r.reclaim(0), 0u);  // GPU has not finished anything
  VI_CHECK_EQ(r.reclaim(1), 1u);  // frame 1 done -> its 768 bytes come back
  VI_CHECK_EQ(r.used(), 256ull);
  VI_CHECK_EQ(r.allocate(512, 256).value_or(~0ull), 0ull);  // reuses frame 1's memory
  VI_CHECK(!r.allocate(300, 256).has_value());              // [512,768) is only 256 bytes
  r.end_frame(3);
  VI_CHECK_EQ(r.reclaim(3), 2u);
  VI_CHECK_EQ(r.used(), 0ull);
  VI_CHECK_EQ(r.frames_in_flight(), 0u);
}

VI_TEST(ring_wrap_waste_accounting) {
  LinearRing r(1024, 4);
  VI_CHECK_EQ(r.allocate(700, 256).value_or(~0ull), 0ull);
  r.end_frame(1);
  VI_CHECK_EQ(r.allocate(200, 256).value_or(~0ull), 768ull);  // 68 bytes of padding
  r.end_frame(2);
  r.reclaim(1);
  VI_CHECK_EQ(r.used(), 268ull);
  VI_CHECK_EQ(r.allocate(300, 256).value_or(~0ull), 0ull);  // wraps: [968,1024) wasted
  VI_CHECK_EQ(r.used(), 268ull + 56ull + 300ull);
  r.end_frame(3);
  r.reclaim(3);
  VI_CHECK_EQ(r.used(), 0ull);
}

// A frame that begins after every earlier frame was reclaimed restarts at offset 0 instead of continuing after the
// last allocation. On the GPU path whether that happens depends on how far the GPU got (ring_gpu_reuse_after_fence).
VI_TEST(ring_restarts_at_zero_when_empty) {
  LinearRing r(1024, 2);
  VI_CHECK_EQ(r.allocate(64, 256).value_or(~0ull), 0ull);
  VI_CHECK_EQ(r.allocate(64, 256).value_or(~0ull), 256ull);
  r.end_frame(1);
  VI_CHECK_EQ(r.allocate(64, 256).value_or(~0ull), 512ull);  // frame 1 still in flight: continue after it
  r.end_frame(2);
  VI_CHECK_EQ(r.reclaim(2), 2u);
  VI_CHECK_EQ(r.used(), 0ull);
  VI_CHECK_EQ(r.allocate(64, 256).value_or(~0ull), 0ull);  // empty ring: restart at 0, not at 768
}

VI_TEST(ring_randomized_no_overlap) {
  // Deterministic LCG; simulates a CPU producing frames while a "GPU" completes them with lag.
  uint64_t state = 0x1234567ull;
  auto rnd = [&](uint64_t n) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return (state >> 33) % n;
  };
  const uint64_t cap = 64 * 1024;
  LinearRing r(cap, 3);
  std::vector<Live> live;
  uint64_t fence = 0, completed = 0, allocations = 0;
  bool overlap = false, misaligned = false, out_of_bounds = false;
  for (uint64_t frame = 1; frame <= 3000; ++frame) {
    // "GPU" completes a random number of outstanding frames; CPU waits when 3 are in flight.
    if (fence > completed) completed += rnd(fence - completed + 1);
    if (r.frames_in_flight() >= 3) completed = std::max(completed, r.oldest_pending_fence());
    r.reclaim(completed);
    std::erase_if(live, [&](const Live& l) { return l.frame <= completed; });
    const uint64_t n = 1 + rnd(8);
    for (uint64_t k = 0; k < n; ++k) {
      const uint64_t size = 1 + rnd(5000);
      const uint64_t align = uint64_t{1} << rnd(9);  // 1..256
      const auto off = r.allocate(size, align);
      if (!off) continue;
      ++allocations;
      misaligned |= (*off % align) != 0;
      out_of_bounds |= *off + size > cap;
      for (const Live& l : live) overlap |= *off < l.off + l.size && l.off < *off + size;
      live.push_back({*off, size, frame});
    }
    r.end_frame(++fence);
  }
  r.reclaim(fence);
  VI_CHECK(!overlap);
  VI_CHECK(!misaligned);
  VI_CHECK(!out_of_bounds);
  VI_CHECK(allocations > 3000);
  VI_CHECK_EQ(r.used(), 0ull);
}

// ---------------------------------------------------------------------------------------------------
// GPU: compute round-trip through each strategy
// ---------------------------------------------------------------------------------------------------
VI_TEST(uma_compute_roundtrip_all_strategies) {
  auto dev = device_or_skip();
  ID3D12Device* d = dev->d3d();
  const MemoryArchitecture arch = query_memory_architecture(d);
  const RootSignature rs = create_compute_root_signature(d);
  const NullBindings nulls(d);
  const auto pso = create_compute_pso(d, rs, ShaderId::TransformCS);

  // Deliberately not a multiple of the 256-thread group: the tail threads must be bounds-guarded.
  constexpr uint32_t N = (1u << 20) + 17;
  constexpr uint32_t kGuard = 256;  // sentinel elements after N that must stay untouched
  constexpr uint32_t kSentinel = 0xDEADBEEFu;
  constexpr uint32_t mul = 3, add = 7;

  for (UmaStrategy s : applicable_strategies(arch)) {
    const UmaAllocator alloc(d, arch, s);
    std::vector<uint32_t> in(N);
    for (uint32_t i = 0; i < N; ++i) in[i] = pattern(i, static_cast<uint32_t>(s));

    StreamingBuffer input = alloc.create_streaming_buffer(uint64_t{N} * 4, D3D12_RESOURCE_FLAG_NONE, L"test.input");
    VI_CHECK_EQ(input.zero_copy(), s != UmaStrategy::ClassicStaging);
    input.write(0, std::as_bytes(std::span(in)));
    Buffer out = alloc.create_buffer(uint64_t{N + kGuard} * 4, BufferUsage::GpuOnly,
                                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, L"test.output");
    Buffer rb = alloc.create_buffer(uint64_t{N + kGuard} * 4, BufferUsage::Readback, D3D12_RESOURCE_FLAG_NONE,
                                    L"test.readback");
    VI_REQUIRE(rb.cpu != nullptr);

    CommandContext ctx(d, D3D12_COMMAND_LIST_TYPE_DIRECT);
    ID3D12GraphicsCommandList* cl = ctx.list();
    input.record_upload(cl, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    transition(cl, out.resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    // 1) fill everything (incl. guard) with the sentinel, 2) transform the first N elements.
    record_transform(cl, rs, pso.Get(), nulls, N + kGuard, 0, kSentinel, 0, 0, out.gpu_va);
    uav_barrier(cl, out.resource.Get());
    record_transform(cl, rs, pso.Get(), nulls, N, mul, add, 1, input.gpu_va(), out.gpu_va);
    transition(cl, out.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cl->CopyBufferRegion(rb.resource.Get(), 0, out.resource.Get(), 0, rb.size);
    dev->queue().execute_and_wait(ctx);

    std::vector<uint32_t> got(N + kGuard);
    std::memcpy(got.data(), rb.cpu, got.size() * 4);  // READBACK = cached WRITE_BACK pages
    uint32_t bad = 0, guard_bad = 0;
    for (uint32_t i = 0; i < N; ++i) bad += got[i] != in[i] * mul + add;
    for (uint32_t i = N; i < N + kGuard; ++i) guard_bad += got[i] != kSentinel;
    std::printf("  strategy=%s zero_copy=%d mismatches=%u guard_violations=%u\n", to_string(s), input.zero_copy(),
                bad, guard_bad);
    VI_CHECK_EQ(bad, 0u);
    VI_CHECK_EQ(guard_bad, 0u);
  }
  expect_no_validation_errors(*dev);
}

// ---------------------------------------------------------------------------------------------------
// GPU: zero-copy (GPU upload heap, and custom L0 on UMA): the GPU sees CPU writes in place, no copy
// ---------------------------------------------------------------------------------------------------
namespace {
void zero_copy_rounds(vi::gpu::Device& dev, UmaStrategy s) {
  ID3D12Device* d = dev.d3d();
  const MemoryArchitecture arch = query_memory_architecture(d);
  const UmaAllocator alloc(d, arch, s);
  const RootSignature rs = create_compute_root_signature(d);
  const NullBindings nulls(d);
  const auto pso = create_compute_pso(d, rs, ShaderId::TransformCS);
  constexpr uint32_t N = 65536 + 3;

  Buffer shared = alloc.create_buffer(uint64_t{N} * 4, BufferUsage::CpuWriteGpuRead, D3D12_RESOURCE_FLAG_NONE,
                                      L"test.zero_copy");
  VI_REQUIRE(shared.cpu != nullptr);
  if (s == UmaStrategy::GpuUploadHeap) VI_CHECK(shared.heap_type == D3D12_HEAP_TYPE_GPU_UPLOAD);
  if (s == UmaStrategy::CustomHeapL0) {
    VI_CHECK(shared.heap_type == D3D12_HEAP_TYPE_CUSTOM);
    const D3D12_HEAP_PROPERTIES hp = alloc.cpu_write_heap();
    VI_CHECK(hp.MemoryPoolPreference == D3D12_MEMORY_POOL_L0);
    VI_CHECK(hp.CPUPageProperty == (arch.cache_coherent_uma ? D3D12_CPU_PAGE_PROPERTY_WRITE_BACK
                                                            : D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE));
  }
  Buffer out = alloc.create_buffer(uint64_t{N} * 4, BufferUsage::GpuOnly, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  Buffer rb = alloc.create_buffer(uint64_t{N} * 4, BufferUsage::Readback);
  CommandContext ctx(d, D3D12_COMMAND_LIST_TYPE_DIRECT);

  // Several rounds: CPU rewrites the SAME mapped pages each time (after the previous fence), the GPU
  // reads them directly. No upload/copy command is ever recorded for `shared`.
  for (uint32_t round = 0; round < 3; ++round) {
    std::vector<uint32_t> src(N);
    for (uint32_t i = 0; i < N; ++i) src[i] = pattern(i, 100 + round);
    std::memcpy(shared.cpu, src.data(), src.size() * 4);  // sequential WC stores, never read back
    _mm_sfence();

    ctx.reset();
    ID3D12GraphicsCommandList* cl = ctx.list();
    record_transform(cl, rs, pso.Get(), nulls, N, 1, round, 1, shared.gpu_va, out.gpu_va);  // out = src + round
    uav_barrier(cl, out.resource.Get());
    transition(cl, out.resource.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cl->CopyBufferRegion(rb.resource.Get(), 0, out.resource.Get(), 0, rb.size);
    dev.queue().execute_and_wait(ctx);

    uint32_t bad = 0;
    const auto* got = reinterpret_cast<const uint32_t*>(rb.cpu);
    for (uint32_t i = 0; i < N; ++i) bad += got[i] != src[i] + round;
    VI_CHECK_EQ(bad, 0u);
  }
}
}  // namespace

VI_TEST(gpu_upload_heap_zero_copy) {
  auto dev = device_or_skip();
  const MemoryArchitecture arch = query_memory_architecture(dev->d3d());
  if (!arch.gpu_upload_heap) VI_SKIP("D3D12_OPTIONS16.GPUUploadHeapSupported is FALSE on this device/runtime");
  zero_copy_rounds(*dev, UmaStrategy::GpuUploadHeap);
  expect_no_validation_errors(*dev);
}

VI_TEST(custom_l0_heap_zero_copy) {
  auto dev = device_or_skip();
  const MemoryArchitecture arch = query_memory_architecture(dev->d3d());
  if (!arch.uma) VI_SKIP("adapter is not UMA");
  zero_copy_rounds(*dev, UmaStrategy::CustomHeapL0);
  expect_no_validation_errors(*dev);
}

// ---------------------------------------------------------------------------------------------------
// GPU: frame ring reuse after fence
// ---------------------------------------------------------------------------------------------------
VI_TEST(ring_gpu_reuse_after_fence) {
  auto dev = device_or_skip();
  ID3D12Device* d = dev->d3d();
  const UmaAllocator alloc(d, query_memory_architecture(d));
  const RootSignature rs = create_compute_root_signature(d);
  const NullBindings nulls(d);
  const auto gather = create_compute_pso(d, rs, ShaderId::CbGatherCS);
  const auto fma = create_compute_pso(d, rs, ShaderId::FmaCS);

  constexpr uint32_t kFrames = 10, kBlocks = 2, kInFlight = 2;
  // Exactly kInFlight frames x kBlocks x 256 B: frame f+2 can only proceed by reusing frame f's bytes,
  // which is legal only after frame f's fence completed.
  FrameRing ring(alloc, kInFlight * kBlocks * 256, kInFlight, L"test.ring");
  constexpr uint32_t kOutWords = kFrames * kBlocks * 16;
  Buffer out = alloc.create_buffer(kOutWords * 4, BufferUsage::GpuOnly, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  Buffer busy = alloc.create_buffer(1024 * 256 * 4, BufferUsage::GpuOnly, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  std::array<std::unique_ptr<CommandContext>, kInFlight> ctx;
  for (auto& c : ctx) {
    c = std::make_unique<CommandContext>(d, D3D12_COMMAND_LIST_TYPE_DIRECT);
    c->close();
  }

  std::vector<uint64_t> offsets;
  std::vector<bool> began_empty;  // per frame: every earlier frame had been reclaimed when it began
  uint32_t max_in_flight = 0;
  for (uint32_t f = 0; f < kFrames; ++f) {
    ring.begin_frame(dev->queue());  // waits for frame f-2 if needed, then reclaims
    began_empty.push_back(ring.ring().used() == 0);
    CommandContext& c = *ctx[f % kInFlight];
    c.reset();
    ID3D12GraphicsCommandList* cl = c.list();
    // Keep the GPU busy first so the CPU races ahead: stale reuse would corrupt constants.
    ComputeArgs busy_args;
    busy_args.constants = {64, std::bit_cast<uint32_t>(0.999f), std::bit_cast<uint32_t>(0.001f), 1024 * 256, 0, 0, 0, 0};
    busy_args.uav = busy.gpu_va;
    bind_compute(cl, rs, fma.Get(), busy_args, nulls);
    cl->Dispatch(1024, 1, 1);
    for (uint32_t b = 0; b < kBlocks; ++b) {
      std::array<uint32_t, 16> values{};
      for (uint32_t k = 0; k < 16; ++k) values[k] = f * 1000 + b * 100 + k;
      const auto a = ring.push(std::as_bytes(std::span(values)));
      VI_REQUIRE(a.has_value());
      VI_CHECK_EQ(a->gpu % D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT, 0ull);
      offsets.push_back(a->offset);
      ComputeArgs g;
      g.constants = {(f * kBlocks + b) * 16, kOutWords, 0, 0, 0, 0, 0, 0};
      g.uav = out.gpu_va;
      g.cbv = a->gpu;
      bind_compute(cl, rs, gather.Get(), g, nulls);
      cl->Dispatch(1, 1, 1);
    }
    const uint64_t fence = dev->queue().execute(c);
    ring.end_frame(fence);
    max_in_flight = std::max(max_in_flight, ring.ring().frames_in_flight());
  }
  dev->queue().flush();
  ring.reclaim(dev->queue().completed_value());
  VI_CHECK_EQ(ring.ring().used(), 0ull);
  VI_CHECK(max_in_flight <= kInFlight);

  // Exact placement (LinearRing contract, ring_restarts_at_zero_when_empty). begin_frame leaves at most frame f-1
  // in flight. If it still is, frame f takes the other half of the ring: the bytes of frame f-2. If the GPU had
  // already finished it, the ring is empty and frame f restarts at offset 0. Which case occurs depends on how far
  // the GPU got, so each frame is checked against the case it actually met.
  constexpr uint64_t kFrameBytes = kBlocks * 256;
  constexpr uint64_t kRingBytes = kInFlight * kFrameBytes;
  VI_REQUIRE(began_empty.size() == kFrames && began_empty.front());
  for (uint32_t f = 0; f < kFrames; ++f) {
    const uint64_t first = began_empty[f] ? 0 : (offsets[(f - 1) * kBlocks] + kFrameBytes) % kRingBytes;
    for (uint32_t b = 0; b < kBlocks; ++b) VI_CHECK_EQ(offsets[f * kBlocks + b], first + b * 256);
  }

  const auto got = to_u32(readback_buffer(*dev, out.resource.Get(), 0, kOutWords * 4));
  uint32_t bad = 0;
  for (uint32_t f = 0; f < kFrames; ++f)
    for (uint32_t b = 0; b < kBlocks; ++b)
      for (uint32_t k = 0; k < 16; ++k) bad += got[(f * kBlocks + b) * 16 + k] != f * 1000 + b * 100 + k;
  VI_CHECK_EQ(bad, 0u);
  expect_no_validation_errors(*dev);
}
