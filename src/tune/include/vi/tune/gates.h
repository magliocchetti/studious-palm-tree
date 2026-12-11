#pragma once
// Per-run validity gates (docs/PHASE1_DESIGN.md "tune_core" (g)). Every failure is recorded with its gate name and
// reason; a run with any failure is invalid and excluded from inference. Tags never invalidate a run.
//
//   capture          the capture started, and its health is valid (no events lost, buffers lost, overflowed presents)
//   knobs_achieved   every requested process knob reads back equal to the request (procctl KnobOutcome::ok)
//   power_events     no effective-power-mode or AC/DC change inside the window (initial notifications are the
//                    baseline, never a change)
//   telemetry        the telemetry window summary is valid (every available energy / busy source covers the window
//                    with non-decreasing counters; vi::telemetry::summarize)
//   foreground       the target owned the foreground window in >= 99 % of the 10 Hz focus samples
//   settings_drift   every written settings file still holds the planned bytes after the run
//   environment      HAGS, graphics driver and refresh rate unchanged since sweep start
//   tail_frames      enough app frames for the 1 % low: ceil(0.01 n) >= 20 (vi::stats::tail_count), i.e. n >= 1901
//   frames_missing   a fixed-work benchmark produced fewer measured frames than requested
//   process_exit     the benchmark process exited by itself with code 0 (direct launches), and did not time out
// Tags: fg_unverified (frame generation requested, no Intel XeSS-FG frame type seen: driver behaviour UNVERIFIED),
// noisy (foreign CPU time well above the null-workload baseline), wsl_vm_running, defender_active.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "vi/capture/capture.h"
#include "vi/core/json.h"
#include "vi/procctl/procctl.h"
#include "vi/telemetry/telemetry.h"
#include "vi/tune/interfaces.h"
#include "vi/tune/settings_txn.h"

namespace vi::tune {

struct FocusSample {
  int64_t qpc = 0;
  bool target_foreground = false;
};

struct GateConfig {
  double min_foreground_frac = 0.99;
  double tail_pct = 1.0;      // the low the objective needs (1 % low)
  size_t min_tail_frames = 20;
  double noisy_factor = 2.0;  // foreign CPU > factor x null baseline + noisy_abs_s -> 'noisy'
  double noisy_abs_s = 0.5;
  double defender_active_s = 0.5;  // Defender CPU seconds in the window that tag the run
};

struct GateInput {
  std::string capture_source;  // "etw" | "inproc"
  std::string capture_error;   // non-empty: the capture failed
  capture::Health health;
  std::vector<procctl::KnobOutcome> knobs;  // requested knobs only
  std::string knob_error;                   // whole-call failure of the knob apply
  const telemetry::WindowSummary* telemetry = nullptr;
  std::string telemetry_error;  // non-empty: the sampler did not start
  std::vector<telemetry::PowerEvent> power_events;  // the run's events (filtered to the window here)
  int64_t qpc_begin = 0, qpc_end = 0;
  std::vector<FocusSample> focus;  // samples inside the window
  std::vector<DriftEntry> drift;
  std::optional<EnvironmentInfo> env_at_sweep_start;
  std::optional<EnvironmentInfo> env_now;
  std::optional<double> foreign_cpu_s;
  std::optional<double> null_foreign_cpu_s;
  size_t app_frames = 0;
  std::optional<size_t> frames_requested;  // fixed-work benchmarks
  size_t frames_measured = 0;
  bool fg_requested = false;
  size_t fg_frames = 0;
  bool timed_out = false;
  bool exited_early = false;  // the game exited before the measurement window ended (time-window runs)
  std::optional<uint32_t> exit_code;  // direct launches
};

struct GateFailure {
  std::string gate;
  std::string reason;
};

struct GateResult {
  bool valid = true;
  std::vector<GateFailure> failures;
  std::vector<std::string> tags;
  bool has_failure(std::string_view gate) const;
  bool has_tag(std::string_view tag) const;
  json::Value to_json() const;
};

GateResult evaluate_gates(const GateInput& in, const GateConfig& cfg = {});

// The environment gate's comparison: one reason for each gate-relevant field (HAGS, graphics driver, refresh rate) that
// differs between `start` and `now`; empty when they all match. `vi_tune sweep --resume` applies it to the environment
// recorded when the sweep started.
std::vector<std::string> environment_changes(const EnvironmentInfo& start, const EnvironmentInfo& now);

}  // namespace vi::tune
