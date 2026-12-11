#include "vi/gpu/microbench.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <vector>

#include "vi/core/timer.h"
#include "vi/gpu/device.h"
#include "vi/gpu/kernels.h"

namespace vi::gpu {
namespace {

using vi::json::Value;

constexpr uint32_t kGroup = compute_root::kGroupSize;
constexpr uint32_t kFmaPerTrip = 128;   // fma_cs.hlsl: 8 chains x 16 unrolled steps
constexpr uint32_t kTimestampSlots = 2;

// Copy pattern (Knuth multiplicative hash constant): every element distinct, so a misplaced or stale
// 16-byte chunk is detected by the spot checks.
constexpr uint32_t kPatternMul = 2654435761u;
constexpr uint32_t kPatternAdd = 12345u;

double median(std::vector<double> v) {
  if (v.empty()) return 0.0;
  std::sort(v.begin(), v.end());
  const size_t n = v.size();
  return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

Value array_of(const std::vector<double>& v) {
  Value a = Value::array();
  for (double x : v) a.push(x);
  return a;
}

// Records `body` between two timestamp queries, executes, waits, returns GPU seconds.
class GpuTimer {
 public:
  GpuTimer(Device& dev, uint64_t frequency) : dev_(dev), freq_(frequency) {
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = kTimestampSlots;
    qd.NodeMask = 0;
    VI_GPU_CHECK(dev.d3d()->CreateQueryHeap(&qd, IID_PPV_ARGS(&heap_)));
    readback_ = create_buffer(dev.d3d(), kTimestampSlots * sizeof(uint64_t), heap_properties(D3D12_HEAP_TYPE_READBACK),
                              D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE, L"vi.bench.timestamps");
    VI_GPU_CHECK(readback_->Map(0, nullptr, &mapped_));
  }
  ~GpuTimer() {
    if (mapped_) readback_->Unmap(0, nullptr);
  }
  GpuTimer(const GpuTimer&) = delete;
  GpuTimer& operator=(const GpuTimer&) = delete;

  double measure(CommandContext& ctx, const std::function<void(ID3D12GraphicsCommandList*)>& body) {
    ctx.reset();
    ID3D12GraphicsCommandList* cl = ctx.list();
    cl->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
    body(cl);
    cl->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
    cl->ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, kTimestampSlots, readback_.Get(), 0);
    dev_.queue().execute_and_wait(ctx);
    uint64_t t[kTimestampSlots];
    std::memcpy(t, mapped_, sizeof t);
    if (t[1] <= t[0]) return 0.0;
    return static_cast<double>(t[1] - t[0]) / static_cast<double>(freq_);
  }

 private:
  Device& dev_;
  uint64_t freq_;
  ComPtr<ID3D12QueryHeap> heap_;
  ComPtr<ID3D12Resource> readback_;
  void* mapped_ = nullptr;
};

}  // namespace

Value run_microbench(Device& dev, const MicrobenchOptions& opt) {
  Value out;
  vi::Stopwatch wall;
  ID3D12Device* d = dev.d3d();
  const uint64_t freq = dev.queue().timestamp_frequency();
  out["timestamp_frequency_hz"] = freq;
  if (freq == 0) {
    out["error"] = "direct queue timestamp frequency unavailable";
    return out;
  }
  auto budget_left = [&] { return wall.elapsed_ms() < opt.time_budget_s * 1000.0; };

  const RootSignature rs = create_compute_root_signature(d);
  const NullBindings nulls(d);
  const ComPtr<ID3D12PipelineState> pso_fma = create_compute_pso(d, rs, ShaderId::FmaCS);
  const ComPtr<ID3D12PipelineState> pso_copy = create_compute_pso(d, rs, ShaderId::CopyCS);
  const ComPtr<ID3D12PipelineState> pso_empty = create_compute_pso(d, rs, ShaderId::EmptyCS);
  const ComPtr<ID3D12PipelineState> pso_transform = create_compute_pso(d, rs, ShaderId::TransformCS);
  GpuTimer timer(dev, freq);
  CommandContext ctx(d, D3D12_COMMAND_LIST_TYPE_DIRECT, L"vi.bench_cl");
  ctx.close();

  // ---- FP32 FMA throughput ------------------------------------------------------------------------
  {
    Value r;
    const uint64_t threads = static_cast<uint64_t>(opt.fma_groups) * kGroup;
    const double flops = static_cast<double>(threads) * opt.fma_iterations * kFmaPerTrip * 2.0;
    r["threads"] = threads;
    r["iterations_per_thread"] = opt.fma_iterations;
    r["flops_per_dispatch"] = flops;
    try {
      if (opt.fma_groups == 0 || opt.fma_groups > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION)
        throw GpuError("fma_groups must be in [1, 65535]", E_INVALIDARG);
      ComPtr<ID3D12Resource> out_buf =
          create_buffer(d, threads * 4, heap_properties(D3D12_HEAP_TYPE_DEFAULT), D3D12_RESOURCE_STATE_COMMON,
                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, L"vi.bench.fma_out");
      ComputeArgs a;
      a.constants = {opt.fma_iterations, std::bit_cast<uint32_t>(0.999999f), std::bit_cast<uint32_t>(1.0e-6f),
                     static_cast<uint32_t>(threads), 0, 0, 0, 0};
      a.uav = out_buf->GetGPUVirtualAddress();
      auto body = [&](ID3D12GraphicsCommandList* cl) {
        bind_compute(cl, rs, pso_fma.Get(), a, nulls);
        cl->Dispatch(opt.fma_groups, 1, 1);
      };
      timer.measure(ctx, body);  // warm-up (clock ramp, shader upload)
      std::vector<double> tflops;
      for (uint32_t i = 0; i < opt.fma_reps && budget_left(); ++i) {
        const double s = timer.measure(ctx, body);
        if (s > 0.0) tflops.push_back(flops / s / 1.0e12);
      }
      // Results must be finite: proves the kernel really executed the FMA chains on sane values.
      const auto bytes = readback_buffer(dev, out_buf.Get(), 0, 64 * 4);
      bool finite = true;
      for (size_t i = 0; i < 64; ++i) {
        float f;
        std::memcpy(&f, bytes.data() + i * 4, 4);
        finite = finite && std::isfinite(f) && f > 0.0f;
      }
      r["results_finite"] = finite;
      r["samples_tflops"] = array_of(tflops);
      r["best_tflops"] = tflops.empty() ? 0.0 : *std::max_element(tflops.begin(), tflops.end());
      r["median_tflops"] = median(tflops);
    } catch (const std::exception& e) {
      r["error"] = e.what();
    }
    out["fp32_fma"] = std::move(r);
  }

  // ---- buffer copy bandwidth: compute kernel and copy engine path ----------------------------------
  {
    Value rc, re;
    const uint64_t bytes = opt.copy_bytes & ~uint64_t{15};
    rc["bytes"] = bytes;
    re["bytes"] = bytes;
    rc["note"] = "GBps = bytes copied / s (1e9); traffic_GBps counts read + write";
    re["note"] = "ID3D12GraphicsCommandList::CopyBufferRegion on the direct queue";
    try {
      if (!budget_left()) throw GpuError("time budget exhausted before copy phase", E_ABORT);
      // ByteAddressBuffer offsets are 32-bit: the kernels address at most 4 GiB.
      if (bytes < 16 || bytes > 0xFFFFFFF0ull) throw GpuError("copy_bytes must be in [16, 4 GiB)", E_INVALIDARG);
      ComPtr<ID3D12Resource> src = create_buffer(d, bytes, heap_properties(D3D12_HEAP_TYPE_DEFAULT),
                                                 D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                                 L"vi.bench.copy_src");
      ComPtr<ID3D12Resource> dst = create_buffer(d, bytes, heap_properties(D3D12_HEAP_TYPE_DEFAULT),
                                                 D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                                 L"vi.bench.copy_dst");
      const uint32_t words = static_cast<uint32_t>(bytes / 4);
      // Fill src with the pattern (also commits/touches every page before timing).
      timer.measure(ctx, [&](ID3D12GraphicsCommandList* cl) {
        record_transform(cl, rs, pso_transform.Get(), nulls, words, kPatternMul, kPatternAdd, 0, 0,
                         src->GetGPUVirtualAddress());
      });

      const uint64_t count16 = bytes / 16;
      const uint32_t groups = 4096;  // 1M threads; grid-stride covers the rest
      ComputeArgs a;
      a.constants = {static_cast<uint32_t>(count16), groups * kGroup, 0, 0, 0, 0, 0, 0};
      a.srv = src->GetGPUVirtualAddress();
      a.uav = dst->GetGPUVirtualAddress();
      auto compute_copy = [&](ID3D12GraphicsCommandList* cl) {
        bind_compute(cl, rs, pso_copy.Get(), a, nulls);
        cl->Dispatch(groups, 1, 1);
      };
      auto engine_copy = [&](ID3D12GraphicsCommandList* cl) { cl->CopyBufferRegion(dst.Get(), 0, src.Get(), 0, bytes); };

      auto run = [&](Value& r, const std::function<void(ID3D12GraphicsCommandList*)>& body) {
        timer.measure(ctx, body);  // warm-up
        std::vector<double> gbps;
        for (uint32_t i = 0; i < opt.copy_reps && budget_left(); ++i) {
          const double s = timer.measure(ctx, body);
          if (s > 0.0) gbps.push_back(static_cast<double>(bytes) / s / 1.0e9);
        }
        // Spot-check head and tail of dst against the pattern.
        const uint64_t probe = std::min<uint64_t>(4096, bytes);
        bool ok = true;
        for (uint64_t off : {uint64_t{0}, bytes - probe}) {
          const auto got = readback_buffer(dev, dst.Get(), off, probe);
          for (uint64_t i = 0; i < probe / 4; ++i) {
            uint32_t v;
            std::memcpy(&v, got.data() + i * 4, 4);
            const uint32_t idx = static_cast<uint32_t>(off / 4 + i);
            ok = ok && v == idx * kPatternMul + kPatternAdd;
          }
        }
        r["verified"] = ok;
        r["samples_GBps"] = array_of(gbps);
        const double best = gbps.empty() ? 0.0 : *std::max_element(gbps.begin(), gbps.end());
        r["best_GBps"] = best;
        r["median_GBps"] = median(gbps);
        r["best_traffic_GBps"] = best * 2.0;
      };
      run(rc, compute_copy);
      // Clear dst between methods so the engine-copy verification cannot pass on stale data.
      timer.measure(ctx, [&](ID3D12GraphicsCommandList* cl) {
        record_transform(cl, rs, pso_transform.Get(), nulls, words, 0, 0, 0, 0, dst->GetGPUVirtualAddress());
      });
      if (budget_left()) run(re, engine_copy);
      else re["error"] = "time budget exhausted";
    } catch (const std::exception& e) {
      rc["error"] = e.what();
      re["error"] = e.what();
    }
    out["copy_compute"] = std::move(rc);
    out["copy_engine"] = std::move(re);
  }

  // ---- empty dispatch overhead ----------------------------------------------------------------------
  {
    Value r;
    r["dispatches"] = opt.empty_dispatches;
    try {
      if (!budget_left()) throw GpuError("time budget exhausted before dispatch phase", E_ABORT);
      ComputeArgs a;
      auto back_to_back = [&](ID3D12GraphicsCommandList* cl) {
        bind_compute(cl, rs, pso_empty.Get(), a, nulls);
        for (uint32_t i = 0; i < opt.empty_dispatches; ++i) cl->Dispatch(1, 1, 1);
      };
      // A null-resource UAV barrier between dispatches forces each to drain before the next starts:
      // this is the per-dispatch cost of a dependent chain (typical in emulated command streams).
      auto serialized = [&](ID3D12GraphicsCommandList* cl) {
        bind_compute(cl, rs, pso_empty.Get(), a, nulls);
        for (uint32_t i = 0; i < opt.empty_dispatches; ++i) {
          cl->Dispatch(1, 1, 1);
          uav_barrier(cl, nullptr);
        }
      };
      timer.measure(ctx, back_to_back);  // warm-up
      const double n = opt.empty_dispatches ? static_cast<double>(opt.empty_dispatches) : 1.0;
      r["back_to_back_us_per_dispatch"] = timer.measure(ctx, back_to_back) / n * 1.0e6;
      r["serialized_us_per_dispatch"] = timer.measure(ctx, serialized) / n * 1.0e6;
    } catch (const std::exception& e) {
      r["error"] = e.what();
    }
    out["empty_dispatch"] = std::move(r);
  }

  // Spec-sheet reference values for context only (not measured, nothing derived from them). Sources: the fact
  // checks in docs/KNOWLEDGE_INDEX.md, §6.3 "Clock and throughput" and §6.4 "Lunar Lake memory bandwidth".
  Value ref;
  ref["fp32_tflops_spec"] = 3.99;
  ref["fp32_basis"] = "Arc 140V spec: 8 Xe2 cores x 128 FP32 lanes x 2 FLOP/FMA x 1.95 GHz";
  ref["memory_GBps_spec"] = 136.5;
  ref["memory_basis"] = "LPDDR5X-8533, 128-bit bus, shared CPU/GPU/NPU";
  out["reference"] = std::move(ref);
  out["elapsed_s"] = wall.elapsed_ms() / 1000.0;
  out["time_budget_s"] = opt.time_budget_s;
  out["validation_errors"] = dev.validation_error_count();
  return out;
}

}  // namespace vi::gpu
