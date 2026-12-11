// Per-run validity gates (see vi/tune/gates.h).
#include "vi/tune/gates.h"

#include <algorithm>
#include <sstream>

#include "vi/core/frame_stats.h"

namespace vi::tune {

bool GateResult::has_failure(std::string_view gate) const {
  return std::any_of(failures.begin(), failures.end(), [&](const GateFailure& f) { return f.gate == gate; });
}
bool GateResult::has_tag(std::string_view tag) const { return std::find(tags.begin(), tags.end(), tag) != tags.end(); }

json::Value GateResult::to_json() const {
  json::Value o = json::Value::object();
  o["valid"] = valid;
  json::Value f = json::Value::array();
  for (const GateFailure& g : failures) {
    json::Value e = json::Value::object();
    e["gate"] = g.gate;
    e["reason"] = g.reason;
    f.push(std::move(e));
  }
  o["failures"] = std::move(f);
  json::Value t = json::Value::array();
  for (const std::string& s : tags) t.push(s);
  o["tags"] = std::move(t);
  return o;
}

namespace {
std::string fmt(double v) {
  std::ostringstream os;
  os.precision(6);
  os << v;
  return os.str();
}
}  // namespace

GateResult evaluate_gates(const GateInput& in, const GateConfig& cfg) {
  GateResult r;
  auto fail = [&](std::string gate, std::string reason) { r.failures.push_back({std::move(gate), std::move(reason)}); };

  // capture
  if (!in.capture_error.empty()) {
    fail("capture", "capture failed: " + in.capture_error);
  } else if (!in.health.valid()) {
    fail("capture", "capture health: events_lost " + std::to_string(in.health.events_lost) + ", buffers_lost " +
                        std::to_string(in.health.buffers_lost) + ", overflowed_presents " +
                        std::to_string(in.health.overflowed_presents));
  }
  // knobs_achieved
  if (!in.knob_error.empty()) fail("knobs_achieved", "process knobs not applied: " + in.knob_error);
  for (const procctl::KnobOutcome& k : in.knobs) {
    if (!k.ok)
      fail("knobs_achieved", k.knob + ": requested " + k.requested.dump(0) + ", achieved " + k.achieved.dump(0) +
                                 (k.error.failed() ? " (" + procctl::to_string(k.error) + ")" : std::string()));
  }
  // power_events
  uint32_t changes = 0;
  for (const telemetry::PowerEvent& e : in.power_events) {
    if (e.initial) continue;
    if (e.qpc < in.qpc_begin || e.qpc >= in.qpc_end) continue;
    ++changes;
    fail("power_events", std::string(telemetry::to_string(e.kind)) + " changed " + std::to_string(e.old_value) +
                             " -> " + std::to_string(e.new_value) + " during the window");
  }
  if (changes == 0 && in.telemetry && in.telemetry->power_mode_changes > 0)
    fail("power_events", std::to_string(in.telemetry->power_mode_changes) + " power mode change(s) during the window");
  // telemetry
  if (!in.telemetry_error.empty()) fail("telemetry", "telemetry did not start: " + in.telemetry_error);
  if (in.telemetry && !in.telemetry->valid) {
    std::string reasons;
    for (const std::string& s : in.telemetry->invalid_reasons) reasons += (reasons.empty() ? "" : "; ") + s;
    fail("telemetry", "telemetry window invalid: " + reasons);
  }
  // foreground
  if (in.focus.empty()) {
    fail("foreground", "no focus samples in the window");
  } else {
    const auto fg = std::count_if(in.focus.begin(), in.focus.end(), [](const FocusSample& f) { return f.target_foreground; });
    const double frac = static_cast<double>(fg) / static_cast<double>(in.focus.size());
    if (frac < cfg.min_foreground_frac)
      fail("foreground", "target in the foreground for " + fmt(100.0 * frac) + " % of " +
                             std::to_string(in.focus.size()) + " focus samples (needs >= " +
                             fmt(100.0 * cfg.min_foreground_frac) + " %)");
  }
  // settings_drift
  for (const DriftEntry& d : in.drift)
    fail("settings_drift", "settings file '" + d.role + "' (" + d.file_name + ") changed during the run" +
                               (d.error.empty() ? "" : ": " + d.error));
  // environment
  if (in.env_at_sweep_start && in.env_now)
    for (std::string& reason : environment_changes(*in.env_at_sweep_start, *in.env_now))
      fail("environment", std::move(reason));
  // tail_frames
  if (!vi::stats::tail_sufficient(in.app_frames, cfg.tail_pct, cfg.min_tail_frames))
    fail("tail_frames", std::to_string(in.app_frames) + " app frames: the " + fmt(cfg.tail_pct) + " % low averages " +
                            std::to_string(vi::stats::tail_count(in.app_frames, cfg.tail_pct)) + " frames (needs >= " +
                            std::to_string(cfg.min_tail_frames) + ")");
  // frames_missing
  if (in.frames_requested && in.frames_measured < *in.frames_requested)
    fail("frames_missing", std::to_string(in.frames_measured) + " of " + std::to_string(*in.frames_requested) +
                               " requested frames measured");
  // process_exit
  if (in.timed_out) fail("process_exit", "the benchmark did not finish before its timeout");
  if (in.exited_early) fail("process_exit", "the game exited before the measurement window ended");
  if (in.exit_code && *in.exit_code != 0)
    fail("process_exit", "the benchmark process exited with code " + std::to_string(*in.exit_code));

  // tags
  if (in.fg_requested && in.fg_frames == 0) r.tags.push_back("fg_unverified");
  if (in.foreign_cpu_s && in.null_foreign_cpu_s &&
      *in.foreign_cpu_s > cfg.noisy_factor * *in.null_foreign_cpu_s + cfg.noisy_abs_s)
    r.tags.push_back("noisy");
  if (in.env_now && in.env_now->wsl_vm_running) r.tags.push_back("wsl_vm_running");
  if (in.env_now && in.env_now->defender_cpu_s && *in.env_now->defender_cpu_s > cfg.defender_active_s)
    r.tags.push_back("defender_active");

  r.valid = r.failures.empty();
  return r;
}

std::vector<std::string> environment_changes(const EnvironmentInfo& start, const EnvironmentInfo& now) {
  std::vector<std::string> out;
  if (start.hags_enabled != now.hags_enabled) out.push_back("HAGS state changed since sweep start");
  if (start.umd_version != now.umd_version)
    out.push_back("graphics driver changed since sweep start (" + start.umd_version + " -> " + now.umd_version + ")");
  if (start.refresh_hz != now.refresh_hz)
    out.push_back("refresh rate changed since sweep start (" + std::to_string(start.refresh_hz) + " -> " +
                  std::to_string(now.refresh_hz) + " Hz)");
  return out;
}

}  // namespace vi::tune
