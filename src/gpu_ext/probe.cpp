#include "vi/gpu_ext/probe.h"

#include <exception>
#include <functional>
#include <optional>
#include <string>

#include "vi/core/log.h"
#include "vi/core/timer.h"

namespace vi::gpu_ext {

namespace {
// Each section is isolated: a failure (or exception) in one probe never hides the others.
json::Value guarded(const char* what, const std::function<json::Value()>& fn) {
  try {
    vi::Stopwatch sw;
    json::Value v = fn();
    if (v.is_object()) v["probe_seconds"] = sw.elapsed_ms() / 1000.0;
    return v;
  } catch (const std::exception& e) {
    VI_ERROR("gpu_ext: %s probe threw: %s", what, e.what());
    json::Value v;
    v["error"] = std::string("exception: ") + e.what();
    return v;
  }
}
}  // namespace

json::Value probe_gpu_ext(bool run_benchmarks) {
  json::Value out;
  out["schema"] = "vi.gpu_ext.probe/1";
  out["benchmarks"] = run_benchmarks;

  std::optional<D3D12Context> ctx;
  if (auto c = create_d3d12_context()) {
    ctx = std::move(*c);
    out["d3d12"] = ctx->describe();
  } else {
    json::Value e;
    e["error"] = c.error();
    out["d3d12"] = std::move(e);
  }
  ID3D12Device* dev = ctx ? ctx->device.Get() : nullptr;

  out["xess"] = guarded("xess", [&] {
    XessProbeOptions o;
    // xessD3D12Init JITs the XeSS kernels: measured ~12.5 s on the first launch of a new executable
    // (per-application driver cache), ~0.1 s afterwards. Keep the quick probe quick.
    o.init_sr_context = run_benchmarks;
    return probe_xess(dev, o);
  });
  out["directstorage"] = guarded("directstorage", [&] {
    DStorageProbeOptions o;
    if (!run_benchmarks) {
      o.file_size_bytes = 32ull << 20;
      o.iterations = 1;
    }
    return probe_directstorage(dev, o);
  });
  out["npu"] = guarded("npu", [] { return probe_npu(); });
  if (run_benchmarks) {
    out["frame_pacing"] = guarded("frame_pacing", [&] {
      FramePacingConfig fc;
      fc.device = dev;
      return run_frame_pacing(fc);
    });
  }
  return out;
}

}  // namespace vi::gpu_ext
