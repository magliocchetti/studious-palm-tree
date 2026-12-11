#pragma once
// Orchestrator: one measured run of one configuration (docs/PHASE1_DESIGN.md "tune_core" (f)).
//
//   1. preflight (once per sweep): capture privilege / mode, pending undo journal (exit 6), AC power, power mode, stale
//      ETW sessions, environment fingerprint
//   (before any change: the launch mode is selected; a forbidden mode or an elevated token refuses the run untouched)
//   2. SettingsTxn (journal before change)
//   3. PowerModeGuard          only if opted in (RunSpec::power_mode; default none); its dry-run text is shown to the
//                              owner before the change
//   4. BackgroundShaper        only if opted in (RunSpec::shape_background; default false). Its plan excludes the
//                              target's process tree, so it runs right after the target's PID is known (step 6); the
//                              dry-run text is shown to the owner first.
//   5. calibration kernel      telemetry is started first (the sampler must cover every window it summarises), then
//                              vi::runtime::run_int_add_chain(1e9) on a P-class thread: ns + PKG joules = the thermal
//                              covariate
//   6. launch, wait for the PID
//   7. capture (add the target) + telemetry target pid + foreign-CPU sampling
//   8. process knobs within the manifest's tier cap, read back (direct launches apply them before the first
//      instruction runs, through procctl::launch_direct)
//   9. 10 Hz focus sampler
//  10. measurement window [qpc_b, qpc_e) after warmup (fixed-work cli benchmarks: manifest benchmark.window - the
//      app frames with provider frame id in [warmup, warmup + measure), or the LAST `measure` app frames)
//  11. capture.stop(drain_until_qpc = qpc_e); telemetry stop; collect; shutdown
//  12. post-run settings verification: byte drift from the WritePlan -> invalid ('settings_drift')
//  13. restore in reverse order (process knobs, shaping, power mode, settings)
//  14. run_###/: frames.csv, telemetry.jsonl, env.json, knobs.json, settings_hashes.json, summary.json
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vi/core/json.h"
#include "vi/procctl/power_mode.h"
#include "vi/procctl/procctl.h"
#include "vi/tune/adapter.h"
#include "vi/tune/error.h"
#include "vi/tune/gates.h"
#include "vi/tune/interfaces.h"
#include "vi/tune/manifest.h"
#include "vi/tune/scoring.h"

namespace vi::tune {

// Process knobs of a run, as text (the RunSpec / sweep-journal form).
struct ProcKnobs {
  std::optional<std::string> cpu_sets;          // "unset" | "p" | "e" | "all"
  std::optional<std::string> priority;          // "normal" | "above_normal" | "high"
  std::optional<std::string> qos;               // "system" | "high" | "eco"
  std::optional<std::string> timer_resolution;  // "system_managed" | "always_honor" | "allow_ignore"
  std::optional<uint32_t> memory_priority;      // 0..5
  bool empty() const { return !cpu_sets && !priority && !qos && !timer_resolution && !memory_priority; }
  json::Value to_json() const;
  static std::expected<ProcKnobs, std::string> from_json(const json::Value& v);
  // "high" priority counts as the explicit request procctl requires.
  std::expected<procctl::KnobRequest, std::string> to_request() const;
};

struct RunSpec {
  std::string game;
  std::string launch_mode;  // "" = the manifest default
  SettingsDelta settings_delta;
  ProcKnobs proc_knobs;
  bool shape_background = false;                 // opt-in, default OFF (OA-11)
  std::optional<procctl::PowerMode> power_mode;  // opt-in, default none (OA-11)
  uint32_t warmup = 0;                           // frames (cli benchmarks) or seconds
  uint32_t measure = 0;                          // frames (cli benchmarks) or seconds
  uint32_t reps = 6;
  std::string capture = "auto";                  // auto | etw | inproc
  uint32_t cooldown_max_s = 120;
  bool fg_requested = false;                     // frame generation requested (fg_unverified gate)
  json::Value to_json() const;
};

// True when the delta sets a knob named "frame_gen" to anything but "off" (the stand-in's contract).
bool frame_generation_requested(const SettingsDelta& delta);

// Sweep axes may name process knobs as "proc.<field>" (e.g. "proc.cpu_sets" with "p", "e", "all": CPU sets are a
// measured sweep dimension, procctl.h). split_delta separates them from the settings knobs and applies them on top of
// `base`.
inline constexpr std::string_view kProcKnobPrefix = "proc.";
bool is_proc_knob(std::string_view name);
std::expected<std::pair<SettingsDelta, ProcKnobs>, std::string> split_delta(const SettingsDelta& delta,
                                                                            const ProcKnobs& base);

struct Preflight {
  CaptureMode capture_mode = CaptureMode::None;
  bool elevated = true;
  EnvironmentInfo env;
  uint32_t stale_sessions_stopped = 0;
  std::vector<std::string> warnings;
  json::Value to_json() const;
};

struct RunContext {
  uint32_t index = 0;
  uint32_t block = 0;
  std::string phase = "single";  // "null", "screen", "paired", "single"
  std::string config_id;
  std::filesystem::path run_dir;  // <sweep>/run_###
  CaptureMode capture_mode = CaptureMode::None;
  std::optional<EnvironmentInfo> env_at_sweep_start;
  std::optional<double> null_foreign_cpu_s;
  GateConfig gates;
};

// "run_007"
std::string run_dir_name(uint32_t index);

class Orchestrator {
 public:
  Orchestrator(Services& services, GameAdapter& adapter);

  // Step 1. Refuses with exit pending_journal (unrestored journal entries), capture_unavailable (no usable capture
  // mode) or elevated_launch (elevated token and a non-manual launch mode).
  std::expected<Preflight, TuneError> preflight(const RunSpec& spec);

  // Steps 2-14. Returns the run summary (also written to <run_dir>/summary.json). Hard failures before the launch
  // (settings locked, launch refused) return an error; everything after it yields an invalid run with its reasons.
  std::expected<json::Value, TuneError> run_once(const RunSpec& spec, const RunContext& ctx);

 private:
  Services& s_;
  GameAdapter& adapter_;
};

}  // namespace vi::tune
