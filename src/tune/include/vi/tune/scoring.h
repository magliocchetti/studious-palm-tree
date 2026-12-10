#pragma once
// Per-run scoring (docs/PHASE1_DESIGN.md "tune_core" (h)).
//
//   App cadence      MsBetweenAppStart over app frames (MsBetweenPresents fallback), PresentStartTime in the window
//                    (vi::capture::app_cadence_ms).
//   Display cadence  MsBetweenDisplayChange over displayed frames, screen time in the window
//                    (vi::capture::display_cadence_ms).
//   Lows             vi::stats 1 % / 0.1 % lows, reported only when vi::stats::tail_sufficient (>= 20 tail frames),
//                    otherwise "insufficient".
//   Hitch rate       fraction of display intervals longer than 1.5 x the run's median display interval.
//   Bound class      from APP cadence (frame generation halves the display interval and vsync pins it, so display
//                    cadence would mislabel FG / vsync runs): gpu_bound if median MsGPUBusy >= 0.9 x median app
//                    interval, else cpu_bound if median MsCPUBusy >= 0.9 x, else sync_limited if median MsCPUWait
//                    >= 0.5 x, else mixed ("unknown" without app frames).
//   Cadence lock     fraction of display intervals NOT within +-0.5 vblank of 2 vblanks (Decision E: 30 fps on the
//                    60 Hz panel). The vblank period comes from DXGI SyncQPCTime deltas (in-process) or the display
//                    mode, never from DWM timing (config/hardware_profile.json shows 100 Hz DWM timing on a 60 Hz mode).
// Objectives (frame-generation aware; display-cadence lows are reported but never optimised because FG raises them by
// construction): smoothness = maximise the app-cadence 1 % low (tie-break: lower display hitch rate; constraint
// DisplayLatency p99 <= limit when FG or frame-latency knobs vary), latency = minimise DisplayLatency p99,
// efficiency = maximise app fps per PKG watt, cadence_lock = minimise the cadence error fraction.
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vi/capture/capture.h"
#include "vi/core/frame_stats.h"
#include "vi/core/json.h"
#include "vi/telemetry/telemetry.h"

namespace vi::tune {

inline constexpr std::string_view kFrameTypeIntelFg = "Intel XeSS-FG";  // vi::capture FrameRecord::frame_type

struct ScoreInput {
  std::span<const capture::FrameRecord> records;  // the target's stream (see select_target_stream)
  uint64_t qpc_begin = 0, qpc_end = 0;             // measurement window [begin, end)
  double vblank_ms = std::numeric_limits<double>::quiet_NaN();
  const telemetry::WindowSummary* telemetry = nullptr;
  bool fg_requested = false;
};

struct LowMetric {
  double fps = std::numeric_limits<double>::quiet_NaN();
  bool sufficient = false;
  size_t tail_frames = 0;
};

struct RunScore {
  size_t app_frames = 0, display_intervals = 0, presents_in_window = 0;
  vi::stats::FrameTimeStats app, display;
  LowMetric app_low_1pct, app_low_01pct, display_low_1pct, display_low_01pct;
  double hitch_rate = std::numeric_limits<double>::quiet_NaN();
  size_t hitches = 0;
  double dropped_pct = std::numeric_limits<double>::quiet_NaN();
  double display_latency_p50_ms = std::numeric_limits<double>::quiet_NaN();
  double display_latency_p99_ms = std::numeric_limits<double>::quiet_NaN();
  double median_app_interval_ms = std::numeric_limits<double>::quiet_NaN();
  double median_gpu_busy_ms = std::numeric_limits<double>::quiet_NaN();
  double median_cpu_busy_ms = std::numeric_limits<double>::quiet_NaN();
  double median_cpu_wait_ms = std::numeric_limits<double>::quiet_NaN();
  std::string bound_class = "unknown";
  uint64_t pso_compiles = 0;
  double pkg_avg_w = std::numeric_limits<double>::quiet_NaN();
  double joules_per_app_frame = std::numeric_limits<double>::quiet_NaN();
  double vblank_ms = std::numeric_limits<double>::quiet_NaN();
  double cadence_error_frac = std::numeric_limits<double>::quiet_NaN();
  size_t fg_frames = 0;
  bool fg_unverified = false;
  std::map<std::string, size_t> frame_types;
  std::vector<double> app_quantiles_ms;  // app cadence at 0, 1, ..., 100 % (nearest rank); empty without frames
  json::Value to_json() const;
};

// The (pid, swap chain) stream with the most app frames among `pids` (all pids when empty).
std::vector<capture::FrameRecord> select_target_stream(std::span<const capture::FrameRecord> records,
                                                       std::span<const uint32_t> pids);
RunScore score_run(const ScoreInput& in);

enum class Objective : uint8_t { Smoothness, Latency, Efficiency, CadenceLock };
const char* to_string(Objective o);  // "smoothness", "latency", "efficiency", "cadence_lock"
std::optional<Objective> objective_from_string(std::string_view s);

struct ObjectiveValue {
  double raw = std::numeric_limits<double>::quiet_NaN();       // in the metric's own unit
  double oriented = std::numeric_limits<double>::quiet_NaN();  // larger is better (= raw or -raw)
  double tie_break = std::numeric_limits<double>::quiet_NaN(); // smoothness: display hitch rate (lower is better)
  bool defined = false;
  std::string reason;  // why undefined (e.g. "app 1% low insufficient")
  std::string unit;
};
ObjectiveValue objective_value(const RunScore& s, Objective o);
// Same from a run summary's "score" object (report regeneration works from JSON alone).
ObjectiveValue objective_value(const json::Value& score_json, Objective o);

double vblank_from_refresh_hz(uint32_t hz);  // 1000 / hz, NaN for 0

}  // namespace vi::tune
