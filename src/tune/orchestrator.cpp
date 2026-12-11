// One measured run (see vi/tune/orchestrator.h for the step list).
#include "vi/tune/orchestrator.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

#include "vi/capture/frames.h"
#include "vi/core/win.h"
#include "vi/procctl/shaper.h"
#include "vi/tune/report.h"

namespace vi::tune {

using json::Value;

// ---- ProcKnobs ----------------------------------------------------------------------------------------------------

Value ProcKnobs::to_json() const {
  Value o = Value::object();
  if (cpu_sets) o["cpu_sets"] = *cpu_sets;
  if (priority) o["priority"] = *priority;
  if (qos) o["qos"] = *qos;
  if (timer_resolution) o["timer_resolution"] = *timer_resolution;
  if (memory_priority) o["memory_priority"] = *memory_priority;
  return o;
}

std::expected<ProcKnobs, std::string> ProcKnobs::from_json(const Value& v) {
  ProcKnobs k;
  const json::Object* o = v.as_object();
  if (!o) return std::unexpected("proc_knobs must be an object");
  for (const auto& [key, val] : *o) {
    if (key == "memory_priority") {
      const auto u = val.as_uint64();
      if (!u || *u > 5) return std::unexpected("proc_knobs.memory_priority must be 0..5");
      k.memory_priority = static_cast<uint32_t>(*u);
      continue;
    }
    const std::string* s = val.as_string();
    if (!s) return std::unexpected("proc_knobs." + key + " must be a string");
    if (key == "cpu_sets") k.cpu_sets = *s;
    else if (key == "priority") k.priority = *s;
    else if (key == "qos") k.qos = *s;
    else if (key == "timer_resolution") k.timer_resolution = *s;
    else return std::unexpected("proc_knobs: unknown key '" + key + "'");
  }
  if (auto r = k.to_request(); !r) return std::unexpected(r.error());
  return k;
}

std::expected<procctl::KnobRequest, std::string> ProcKnobs::to_request() const {
  procctl::KnobRequest r;
  if (cpu_sets) {
    if (*cpu_sets == "unset") r.cpu_sets = procctl::CpuSetChoice::Unset;
    else if (*cpu_sets == "p") r.cpu_sets = procctl::CpuSetChoice::POnly;
    else if (*cpu_sets == "e") r.cpu_sets = procctl::CpuSetChoice::EOnly;
    else if (*cpu_sets == "all") r.cpu_sets = procctl::CpuSetChoice::All;
    else return std::unexpected("cpu_sets must be unset, p, e or all");
  }
  if (priority) {
    if (*priority == "normal") r.priority = procctl::PriorityChoice::Normal;
    else if (*priority == "above_normal") r.priority = procctl::PriorityChoice::AboveNormal;
    else if (*priority == "high") {
      r.priority = procctl::PriorityChoice::High;
      r.explicit_high = true;
    } else return std::unexpected("priority must be normal, above_normal or high");
  }
  if (qos) {
    if (*qos == "system") r.qos = procctl::QosChoice::System;
    else if (*qos == "high") r.qos = procctl::QosChoice::High;
    else if (*qos == "eco") r.qos = procctl::QosChoice::Eco;
    else return std::unexpected("qos must be system, high or eco");
  }
  if (timer_resolution) {
    if (*timer_resolution == "system_managed") r.timer_resolution = runtime::TimerResolutionPolicy::SystemManaged;
    else if (*timer_resolution == "always_honor") r.timer_resolution = runtime::TimerResolutionPolicy::AlwaysHonor;
    else if (*timer_resolution == "allow_ignore") r.timer_resolution = runtime::TimerResolutionPolicy::AllowIgnore;
    else return std::unexpected("timer_resolution must be system_managed, always_honor or allow_ignore");
  }
  if (memory_priority) {
    if (*memory_priority > 5) return std::unexpected("memory_priority must be 0..5");
    r.memory_priority = *memory_priority;
  }
  return r;
}

Value RunSpec::to_json() const {
  Value o = Value::object();
  o["game"] = game;
  o["launch_mode"] = launch_mode;
  Value d = Value::array();
  for (const auto& [k, v] : settings_delta) {
    Value e = Value::array();
    e.push(k);
    e.push(v.clone());
    d.push(std::move(e));
  }
  o["settings_delta"] = std::move(d);
  o["proc_knobs"] = proc_knobs.to_json();
  o["shape_background"] = shape_background;
  o["power_mode"] = power_mode ? Value(procctl::to_string(*power_mode)) : Value("none");
  o["warmup"] = warmup;
  o["measure"] = measure;
  o["reps"] = reps;
  o["capture"] = capture;
  o["cooldown_max_s"] = cooldown_max_s;
  o["fg_requested"] = fg_requested;
  return o;
}

bool frame_generation_requested(const SettingsDelta& delta) {
  for (const auto& [k, v] : delta)
    if (k == "frame_gen") {
      const std::string* s = v.as_string();
      return !(s && *s == "off");
    }
  return false;
}

bool is_proc_knob(std::string_view name) { return name.starts_with(kProcKnobPrefix); }

std::expected<std::pair<SettingsDelta, ProcKnobs>, std::string> split_delta(const SettingsDelta& delta,
                                                                            const ProcKnobs& base) {
  std::pair<SettingsDelta, ProcKnobs> out;
  out.second = base;
  for (const auto& [k, v] : delta) {
    if (!is_proc_knob(k)) {
      out.first.emplace_back(k, v.clone());
      continue;
    }
    const std::string field = k.substr(kProcKnobPrefix.size());
    Value one = Value::object();
    one[field] = v.clone();
    auto pk = ProcKnobs::from_json(one);
    if (!pk) return std::unexpected("process knob '" + k + "': " + pk.error());
    if (pk->cpu_sets) out.second.cpu_sets = pk->cpu_sets;
    if (pk->priority) out.second.priority = pk->priority;
    if (pk->qos) out.second.qos = pk->qos;
    if (pk->timer_resolution) out.second.timer_resolution = pk->timer_resolution;
    if (pk->memory_priority) out.second.memory_priority = pk->memory_priority;
  }
  return out;
}

Value Preflight::to_json() const {
  Value o = Value::object();
  o["capture_mode"] = to_string(capture_mode);
  o["elevated"] = elevated;
  o["environment"] = vi::tune::to_json(env);
  o["stale_sessions_stopped"] = stale_sessions_stopped;
  Value w = Value::array();
  for (const std::string& s : warnings) w.push(s);
  o["warnings"] = std::move(w);
  return o;
}

std::string run_dir_name(uint32_t index) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "run_%03u", index);
  return buf;
}

// ---- Orchestrator -------------------------------------------------------------------------------------------------

Orchestrator::Orchestrator(Services& services, GameAdapter& adapter) : s_(services), adapter_(adapter) {}

std::expected<Preflight, TuneError> Orchestrator::preflight(const RunSpec& spec) {
  if (!s_.journal) return std::unexpected(make_error(ExitCode::failure, "no undo journal"));
  if (s_.journal->has_pending())
    return std::unexpected(make_error(ExitCode::pending_journal,
                                      std::to_string(s_.journal->pending().size()) +
                                          " unrestored undo-journal entr(y/ies) from an earlier run: run `vi_tune recover`"));
  const GameManifest& m = adapter_.manifest();
  Preflight p;
  p.elevated = is_elevated(s_);
  if (auto l = select_launch_mode(m, spec.launch_mode, p.elevated); !l) return std::unexpected(l.error());

  std::vector<CaptureMode> order;
  if (spec.capture == "auto") {
    order.push_back(m.capture.preferred);
    if (m.capture.fallback != CaptureMode::None) order.push_back(m.capture.fallback);
  } else {
    const auto c = capture_mode_from_string(spec.capture);
    if (!c || *c == CaptureMode::None) return std::unexpected(make_error(ExitCode::usage, "capture must be auto, etw or inproc"));
    if (*c != m.capture.preferred && *c != m.capture.fallback)
      return std::unexpected(make_error(ExitCode::capture_unavailable,
                                        std::string("capture mode ") + to_string(*c) + " is not supported by '" + m.id + "'"));
    order.push_back(*c);
  }
  std::string why;
  for (CaptureMode c : order) {
    const CaptureAvailability a = s_.capture->availability(c);
    if (a.available) {
      p.capture_mode = c;
      break;
    }
    why += std::string(why.empty() ? "" : "; ") + to_string(c) + ": " + a.reason +
           (a.owner_action.empty() ? std::string() : " (" + a.owner_action + ")");
  }
  if (p.capture_mode == CaptureMode::None)
    return std::unexpected(make_error(ExitCode::capture_unavailable, "no capture mode is available: " + why));
  if (p.capture_mode == CaptureMode::Etw) p.stale_sessions_stopped = s_.capture->stop_stale_sessions();
  p.env = s_.telemetry->environment();
  if (p.env.ac_online == std::optional<bool>(false)) p.warnings.push_back("running on battery: results are not comparable with AC runs");
  if (p.env.documents_on_onedrive == std::optional<bool>(true))
    p.warnings.push_back("Documents is under OneDrive: settings files are verified after each write and after each run");
  if (p.env.wsl_vm_running) p.warnings.push_back("the WSL VM is running (background noise): `wsl --shutdown` before measuring");
  if (spec.capture == "auto" && p.capture_mode != m.capture.preferred)
    p.warnings.push_back(std::string("capture fell back to ") + to_string(p.capture_mode) + ": " + why);
  // A swap chain's first present only seeds the capture's metrics and never gets a record (vi/capture/capture.h
  // EtwPresentCapture::stop), so a frame-id window that starts at frame 0 always lacks it (frames_missing).
  if (p.capture_mode == CaptureMode::Etw && m.benchmark.window == "app_frame_id" && spec.warmup == 0)
    p.warnings.push_back("--warmup 0: frame 0 is the swap chain's first present, which an ETW capture never reports; "
                         "every run will fail the frames_missing gate (use --warmup 1 or more)");
  return p;
}

namespace {

void write_json(IFileSystem& fs, const std::filesystem::path& p, const Value& v, std::vector<std::string>& notes) {
  if (auto w = fs.write_atomic(p, dump_canonical(v)); !w)
    notes.push_back("could not write " + vi::to_utf8(p.filename().wstring()) + ": " + w.error());
}

Value delta_to_json(const SettingsDelta& d) {
  Value a = Value::array();
  for (const auto& [k, v] : d) {
    Value e = Value::array();
    e.push(k);
    e.push(v.clone());
    a.push(std::move(e));
  }
  return a;
}

Value num(double d) { return std::isfinite(d) ? Value(d) : Value(); }

}  // namespace

std::expected<Value, TuneError> Orchestrator::run_once(const RunSpec& spec, const RunContext& rc) {
  const GameManifest& m = adapter_.manifest();
  IClock& clock = *s_.clock;
  if (!s_.journal) return std::unexpected(make_error(ExitCode::failure, "no undo journal"));
  if (s_.journal->has_pending())
    return std::unexpected(make_error(ExitCode::pending_journal, "unrestored undo-journal entries: run `vi_tune recover`"));
  if (rc.capture_mode == CaptureMode::None) return std::unexpected(make_error(ExitCode::capture_unavailable, "no capture mode"));
  auto knob_req = spec.proc_knobs.to_request();
  if (!knob_req) return std::unexpected(make_error(ExitCode::usage, knob_req.error()));
  if (auto d = s_.fs->create_directories(rc.run_dir); !d)
    return std::unexpected(make_error(ExitCode::failure, "cannot create the run directory: " + d.error()));
  const bool fixed_frames = m.benchmark.kind == BenchmarkKind::Cli && m.benchmark.measure_unit == "frames";
  const int64_t freq = clock.qpc_frequency();
  std::vector<std::string> notes;
  // The launch mode is checked BEFORE anything changes: a forbidden mode or an elevated token (fail closed) refuses the
  // run without touching the game's settings files, the power mode or any process.
  const auto mode = select_launch_mode(m, spec.launch_mode, is_elevated(s_));
  if (!mode) return std::unexpected(mode.error());
  const bool direct = (*mode)->kind == LaunchKind::Direct;

  // 2. Settings (journal before change).
  auto plan = adapter_.plan(spec.settings_delta);
  if (!plan) return std::unexpected(plan.error());
  if (auto a = adapter_.apply(*plan); !a) return std::unexpected(a.error());

  bool power_applied = false, shaped = false, telemetry_running = false;
  std::optional<procctl::KnobResult> knob_result;
  std::optional<LaunchedProcess> proc;
  std::unique_ptr<ICapture> cap;
  Value shaping = Value();
  std::string power_text;

  auto abort_run = [&](TuneError e) -> std::unexpected<TuneError> {
    if (cap) cap->stop(std::nullopt);
    if (telemetry_running) s_.telemetry->stop();
    if (proc) (void)adapter_.shutdown(*proc);
    if (knob_result && knob_result->journal_id) (void)s_.procctl->restore(*knob_result, *s_.journal);
    if (shaped) (void)s_.procctl->shape_restore();
    if (power_applied) (void)s_.procctl->power_restore();
    if (auto r = adapter_.restore(); !r) e.message += " (settings restore also failed: " + r.error().message + ")";
    return std::unexpected(std::move(e));
  };

  // 3. Power mode (opt-in).
  if (spec.power_mode) {
    procctl::PowerModeRequest req;
    req.ac = *spec.power_mode;
    req.dc = *spec.power_mode;
    power_text = s_.procctl->power_describe(req);
    // The dry run is shown to the owner before the change (design: opt-in changes show a dry-run diff first).
    if (s_.prompt) s_.prompt->info("power mode change (dry run):\n" + power_text);
    if (auto r = s_.procctl->power_apply(req); !r)
      return abort_run(make_error(ExitCode::failure, "power mode change failed: " + procctl::to_string(r.error())));
    power_applied = true;
  }

  // 5. Telemetry, then the calibration kernel (thermal covariate).
  std::string telemetry_error;
  if (auto t = s_.telemetry->start(); !t) telemetry_error = t.error();
  else telemetry_running = true;
  CalibrationSample cal;
  if (s_.calibration) cal = s_.calibration();

  // 6. Launch.
  LaunchRequest lr;
  lr.launch_mode = spec.launch_mode;
  lr.run_dir = rc.run_dir;
  lr.frames = spec.measure;
  lr.warmup_frames = spec.warmup;
  lr.seconds = spec.measure;
  if (direct) lr.pre_resume = *knob_req;
  auto launched = adapter_.launch(lr);
  if (!launched) return abort_run(launched.error());
  proc = std::move(*launched);
  const uint32_t pid = proc->identity.pid;

  // 4. Background shaping (opt-in): the plan excludes the target's tree, so it needs the target's identity.
  if (spec.shape_background) {
    procctl::ShaperConfig cfg;
    for (const std::string& l : m.launcher_images) cfg.launcher_images.push_back(vi::to_wide(l));
    const procctl::ShapePlan sp = s_.procctl->shape_plan(proc->identity, cfg);
    if (s_.prompt) s_.prompt->info("background shaping (dry run):\n" + procctl::describe(sp));
    const auto applied = s_.procctl->shape_apply(sp);
    shaped = true;
    shaping = procctl::to_json(sp);
    size_t failed = 0;
    for (const auto& a : applied)
      if (a.error.failed()) ++failed;
    if (failed) notes.push_back(std::to_string(failed) + " background process(es) could not be shaped");
  }

  // 7. Capture + telemetry target + foreign CPU.
  std::string capture_error;
  cap = s_.capture->create(rc.capture_mode);
  if (!cap) capture_error = "capture backend unavailable";
  else if (auto st = cap->start({pid}); !st) capture_error = st.error();
  if (telemetry_running) s_.telemetry->set_target_pid(pid);
  s_.telemetry->foreign_cpu_begin({pid});

  // 8. Process knobs within the tier cap (direct launches applied them before resuming the child).
  std::string knob_error;
  if (direct) {
    if (!knob_req->empty()) knob_result = proc->pre_resume_knobs;
  } else if (!knob_req->empty()) {
    procctl::ApplyPolicy pol;
    pol.max_tier = m.anti_cheat.max_tier;
    pol.anti_cheat = m.anti_cheat.vendor != "none";
    pol.journal = s_.journal;
    knob_result = s_.procctl->apply(proc->identity, *knob_req, pol);
  }
  if (knob_result && knob_result->error.failed()) knob_error = procctl::to_string(knob_result->error);

  if (auto b = adapter_.start_benchmark(*proc); !b) return abort_run(b.error());

  // 9 + 10. Focus sampler at 10 Hz and the measurement window.
  std::vector<FocusSample> focus_all;
  auto sample_focus = [&] {
    const auto fg = s_.procctl->foreground_pid();
    focus_all.push_back({clock.qpc_now(), fg && *fg == pid});
  };
  bool timed_out = false, exited_early = false;
  int64_t qpc_b = 0, qpc_e = 0, qpc_stop = 0;
  if (fixed_frames) {
    const int64_t deadline = clock.qpc_now() + static_cast<int64_t>(m.benchmark.timeout_s * static_cast<double>(freq));
    while (true) {
      sample_focus();
      const ExitWait w = s_.launcher->wait_exit(*proc, std::chrono::milliseconds(100));
      if (w == ExitWait::Exited) break;
      if (w == ExitWait::Error) {
        notes.push_back("waiting for the benchmark to exit failed");
        break;
      }
      if (clock.qpc_now() >= deadline) {
        timed_out = true;
        break;
      }
    }
    qpc_stop = clock.qpc_now();
  } else {
    const int64_t t0 = clock.qpc_now();
    while (clock.qpc_now() < t0 + static_cast<int64_t>(spec.warmup) * freq) {
      if (s_.launcher->wait_exit(*proc, std::chrono::milliseconds(100)) == ExitWait::Exited) {
        exited_early = true;
        break;
      }
    }
    qpc_b = clock.qpc_now();
    const int64_t end = qpc_b + static_cast<int64_t>(spec.measure) * freq;
    while (!exited_early && clock.qpc_now() < end) {
      sample_focus();
      if (s_.launcher->wait_exit(*proc, std::chrono::milliseconds(100)) == ExitWait::Exited) exited_early = true;
    }
    qpc_e = clock.qpc_now();
    qpc_stop = qpc_e;
  }
  const std::optional<double> foreign_cpu = s_.telemetry->foreign_cpu_end();

  // 11. Stop capture (drain), stop telemetry, collect, shut down.
  if (cap) cap->stop(qpc_stop);
  if (telemetry_running) {
    // telemetry::summarize marks a window invalid unless every source has a sample after its end: keep sampling for
    // more than two periods of the slowest busy source (PDH, 10 Hz) before stopping.
    clock.sleep_ms(250);
    s_.telemetry->stop();
    telemetry_running = false;
  }
  CollectedFrames collected;
  capture::Health health;
  if (cap) {
    health = cap->health();
    if (auto c = cap->collect(rc.run_dir); !c) {
      if (capture_error.empty()) capture_error = c.error();
    } else {
      collected = std::move(*c);
    }
  }
  const std::optional<uint32_t> exit_code = s_.launcher->exit_code(*proc);
  if (auto sd = adapter_.shutdown(*proc); !sd) notes.push_back(sd.error().message);
  proc.reset();
  Value title_results;
  if (auto tr = adapter_.collect(rc.run_dir); !tr) notes.push_back(tr.error().message);
  else title_results = std::move(*tr);

  // Window of a fixed-work benchmark (manifest benchmark.window).
  //  * In-process capture: the renderer writes its measured frames only.
  //  * ETW, app_frame_id: the app frames whose provider frame id is in [warmup, warmup + measure), whatever the capture
  //    reports after them (refrender's post-roll frames, or nothing at the end of the run).
  //  * ETW, trailing_frames: the LAST `measure` app frames. A capture never reports a swap chain's final displayed
  //    present (vi/capture/capture.h EtwPresentCapture::stop), so this is right only for titles that keep presenting
  //    after their measured frames; with refrender it was off by one frame (one warm-up frame in, the last measured
  //    frame out), hence app_frame_id in config/games/refrender.json.
  // Frames the capture lacks are not replaced: frames_measured counts what was captured and the frames_missing gate
  // compares it with the request.
  const std::vector<uint32_t> pids{pid};
  const std::vector<capture::FrameRecord> stream = select_target_stream(collected.records, pids);
  size_t frames_measured = 0;
  if (fixed_frames) {
    const bool by_id = rc.capture_mode != CaptureMode::Inproc && m.benchmark.window == "app_frame_id";
    const uint64_t id_lo = spec.warmup, id_hi = id_lo + spec.measure;
    std::vector<uint64_t> starts;
    std::set<uint32_t> ids;
    for (const capture::FrameRecord& r : stream) {
      if (!r.is_app_frame) continue;
      if (by_id) {
        if (r.app_frame_id < id_lo || r.app_frame_id >= id_hi) continue;
        ids.insert(r.app_frame_id);
      }
      starts.push_back(r.present_start_qpc);
    }
    std::sort(starts.begin(), starts.end());
    if (by_id && starts.empty() && !stream.empty())
      notes.push_back("no captured application frame carries a provider frame id in [" + std::to_string(id_lo) + ", " +
                      std::to_string(id_hi) + "): the title's frame-id markers are off or not captured");
    if (!starts.empty()) {
      size_t first = 0;
      if (rc.capture_mode == CaptureMode::Inproc) {
        frames_measured = collected.inproc_rows;  // the renderer writes measured frames only
      } else if (by_id) {
        frames_measured = ids.size();
      } else {
        const size_t want = spec.measure;
        first = starts.size() > want ? starts.size() - want : 0;
        frames_measured = starts.size() - first;
      }
      qpc_b = static_cast<int64_t>(starts[first]);
      qpc_e = static_cast<int64_t>(starts.back()) + 1;
    }
  }

  // 12. Post-run settings verification.
  const std::vector<DriftEntry> drift = adapter_.verify();
  const EnvironmentInfo env_now = s_.telemetry->environment();

  // 13. Restore in reverse order.
  Value knobs_json = knob_result ? procctl::to_json(*knob_result) : Value();
  if (knob_result && knob_result->journal_id)
    if (auto r = s_.procctl->restore(*knob_result, *s_.journal); !r)
      notes.push_back("process knob restore: " + procctl::to_string(r.error()));
  if (shaped) {
    for (const auto& r : s_.procctl->shape_restore())
      if (r.error.failed()) notes.push_back("shaping restore: " + procctl::to_string(r.error));
  }
  if (power_applied)
    if (auto r = s_.procctl->power_restore(); !r) notes.push_back("power mode restore: " + procctl::to_string(r.error()));
  if (auto r = adapter_.restore(); !r) notes.push_back(r.error().message);

  // Scoring + gates.
  telemetry::WindowSummary tsum;
  telemetry::TelemetryLog tlog;
  double cal_pkg_j = std::numeric_limits<double>::quiet_NaN();
  if (telemetry_error.empty()) {
    tlog = s_.telemetry->log();
    tsum = s_.telemetry->summarize(qpc_b, qpc_e);
    if (cal.qpc_end > cal.qpc_begin) cal_pkg_j = s_.telemetry->summarize(cal.qpc_begin, cal.qpc_end).pkg.energy_j;
  }
  ScoreInput si;
  si.records = stream;
  si.qpc_begin = static_cast<uint64_t>(qpc_b);
  si.qpc_end = static_cast<uint64_t>(qpc_e);
  si.vblank_ms = std::isfinite(collected.vblank_ms) ? collected.vblank_ms : vblank_from_refresh_hz(env_now.refresh_hz);
  si.telemetry = telemetry_error.empty() ? &tsum : nullptr;
  si.fg_requested = spec.fg_requested;
  const RunScore score = score_run(si);

  GateInput gi;
  gi.capture_source = to_string(rc.capture_mode);
  gi.capture_error = capture_error;
  gi.health = health;
  if (knob_result)
    for (const procctl::KnobOutcome& k : knob_result->knobs)
      if (k.attempted || !k.requested.is_null()) gi.knobs.push_back(k);
  gi.knob_error = knob_error;
  gi.telemetry = si.telemetry;
  gi.telemetry_error = telemetry_error;
  gi.power_events = tlog.power_events;
  gi.qpc_begin = qpc_b;
  gi.qpc_end = qpc_e;
  for (const FocusSample& f : focus_all)
    if (f.qpc >= qpc_b && f.qpc < qpc_e) gi.focus.push_back(f);
  gi.drift = drift;
  gi.env_at_sweep_start = rc.env_at_sweep_start;
  gi.env_now = env_now;
  gi.foreign_cpu_s = foreign_cpu;
  gi.null_foreign_cpu_s = rc.null_foreign_cpu_s;
  gi.app_frames = score.app_frames;
  if (fixed_frames) gi.frames_requested = spec.measure;
  gi.frames_measured = frames_measured;
  gi.fg_requested = spec.fg_requested;
  gi.fg_frames = score.fg_frames;
  gi.timed_out = timed_out;
  gi.exited_early = exited_early;
  if (direct) gi.exit_code = exit_code;
  const GateResult gates = evaluate_gates(gi, rc.gates);

  // 14. Run directory.
  Value summary = Value::object();
  summary["schema"] = 1;
  summary["index"] = rc.index;
  summary["phase"] = rc.phase;
  summary["block"] = rc.block;
  summary["config_id"] = rc.config_id;
  summary["run_dir"] = run_dir_name(rc.index);
  summary["game"] = m.id;
  summary["spec"] = spec.to_json();
  summary["capture_source"] = to_string(rc.capture_mode);
  Value window = Value::object();
  window["qpc_begin"] = qpc_b;
  window["qpc_end"] = qpc_e;
  window["seconds"] = freq > 0 ? Value(static_cast<double>(qpc_e - qpc_b) / static_cast<double>(freq)) : Value();
  summary["window"] = std::move(window);
  summary["valid"] = gates.valid;
  summary["gates"] = gates.to_json();
  summary["score"] = score.to_json();
  Value calj = Value::object();
  calj["ns"] = num(cal.ns);
  calj["verified"] = cal.verified;
  calj["pkg_j"] = num(cal_pkg_j);
  summary["calibration"] = std::move(calj);
  summary["telemetry"] = si.telemetry ? tsum.to_json() : Value();
  summary["environment_hash"] = environment_hash(env_now);
  summary["foreign_cpu_s"] = foreign_cpu ? Value(*foreign_cpu) : Value();
  summary["exit_code"] = (direct && exit_code) ? Value(*exit_code) : Value();
  summary["frames_measured"] = static_cast<uint64_t>(frames_measured);
  summary["settings"] = plan->to_json();
  Value dj = Value::array();
  for (const DriftEntry& d : drift) {
    Value e = Value::object();
    e["role"] = d.role;
    e["file_name"] = d.file_name;
    e["expected_sha256"] = d.expected_sha256;
    e["actual_sha256"] = d.actual_sha256;
    dj.push(std::move(e));
  }
  summary["settings_drift"] = std::move(dj);
  summary["knobs"] = knobs_json.clone();
  summary["title_results"] = std::move(title_results);
  Value nj = Value::array();
  for (const std::string& n : notes) nj.push(n);
  summary["notes"] = std::move(nj);

  std::vector<std::string> write_notes;
  IFileSystem& fs = *s_.fs;
  if (auto w = fs.write_atomic(rc.run_dir / "frames.csv",
                               capture::write_frames_csv(collected.records, capture::CaptureConfig{}, true, false));
      !w)
    write_notes.push_back("could not write frames.csv: " + w.error());
  if (telemetry_error.empty())
    if (auto w = fs.write_atomic(rc.run_dir / "telemetry.jsonl", tlog.to_jsonl()); !w)
      write_notes.push_back("could not write telemetry.jsonl: " + w.error());
  write_json(fs, rc.run_dir / "env.json", vi::tune::to_json(env_now), write_notes);
  Value kj = Value::object();
  kj["requested"] = spec.proc_knobs.to_json();
  kj["result"] = knobs_json.clone();
  kj["shaping"] = shaping.clone();
  kj["power_mode"] = power_text;
  write_json(fs, rc.run_dir / "knobs.json", kj, write_notes);
  Value sh = Value::object();
  sh["plan"] = plan->to_json();
  sh["drift"] = summary["settings_drift"].clone();
  write_json(fs, rc.run_dir / "settings_hashes.json", sh, write_notes);
  for (const std::string& n : write_notes) summary["notes"].push(n);
  write_json(fs, rc.run_dir / "summary.json", summary, write_notes);
  return summary;
}

}  // namespace vi::tune
