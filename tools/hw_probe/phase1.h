#pragma once
// hw_probe phase1 section (docs/PHASE1_DESIGN.md "hw_probe_p1"): measured facts the Phase 1 tracks rely on.
//
//   capture        vi::capture::probe_capture_privilege(): privilege STATE only. hw_probe never starts an ETW
//                  session (so the capture stale-session sweep, which only spares vi_*.exe / test_capture_*.exe
//                  owners, can never meet a hw_probe session).
//   telemetry      the Sampler source list (vi::telemetry::probe_sources: open + close, no sampling thread) and
//                  vi::telemetry::query_environment() (HAGS, UMD version, display modes, OS build).
//   procctl        read-back of this process's knobs and a summary of the GetSystemCpuSetInformation
//                  Allocated / AllocatedToTargetProcess flags (vi::procctl::query_state / query_game_mode).
//   d3d12_wave     WaveGetLaneCount() observed with and without [WaveSize(32)] (cs_6_6).
//   groupshared    caps.variable_groupshared_limits echo + cs_6_10 [GroupSharedLimit] round trips.
//   float_probes   f32 denormals under -denorm preserve / ftz, f16 NaN propagation (observations only).
//   graphics_tools whether the D3D12 debug layer (Graphics Tools optional feature) is installed.
//   summary        the headline facts, flattened for docs/HARDWARE_PROFILE.md.
// Every section carries "status": "ok", "component absent" (its library was not linked into this build) or
// "error" (with "error"). A failure in one section never aborts the others.
#include <exception>

#include "vi/core/json.h"
#include "vi/core/log.h"
#include "vi/core/timer.h"

namespace vi::hw_probe {

inline constexpr const char* kPhase1Schema = "studious-palm-tree/hw_probe_phase1/1";
inline constexpr const char* kStatusOk = "ok";
inline constexpr const char* kStatusAbsent = "component absent";
inline constexpr const char* kStatusError = "error";

namespace detail {
// Runs one section; an exception becomes {"status": "error", "error": ...} so the other sections still run.
template <class Fn>
json::Value guarded(const char* name, Fn&& fn) {
  Stopwatch sw;
  json::Value v;
  try {
    v = fn();
  } catch (const std::exception& e) {
    VI_ERROR("phase1.%s failed: %s", name, e.what());
    v = json::Value::object();
    v["status"] = kStatusError;
    v["error"] = e.what();
  } catch (...) {
    VI_ERROR("phase1.%s failed: unknown exception", name);
    v = json::Value::object();
    v["status"] = kStatusError;
    v["error"] = "unknown exception";
  }
  VI_INFO("phase1.%s done in %.1f ms", name, sw.elapsed_ms());
  return v;
}
}  // namespace detail

// The whole "phase1" object. Never throws.
json::Value probe_phase1();

// D3D12 parts (phase1_gpu.cpp): one Device for d3d12_wave, groupshared and float_probes, then the Graphics
// Tools check after that device is gone. Returns an object with exactly those four keys. Never throws.
json::Value probe_phase1_gpu();

}  // namespace vi::hw_probe
