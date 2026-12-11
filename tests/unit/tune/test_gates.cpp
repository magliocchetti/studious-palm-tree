// Validity gates: every gate triggered by a crafted input, and the run-level gates triggered end to end through the
// orchestrator by crafted fakes (fake game, fake capture, fake telemetry, fake process control).
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

#include "tune_fakes.h"
#include "vi/core/fs.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/gates.h"
#include "vi/tune/orchestrator.h"

using namespace vi;
using namespace vi::tune;

namespace {

// A valid baseline input: every gate passes.
GateInput clean() {
  GateInput g;
  g.capture_source = "inproc";
  g.app_frames = 2100;
  g.focus = {{10, true}, {20, true}};
  g.qpc_begin = 0;
  g.qpc_end = 1000;
  return g;
}

// One orchestrated run of the shipped refrender manifest on fakes; returns the run summary.
struct Harness {
  fakes::Rig rig;
  std::unique_ptr<UndoJournal> journal;
  Services s;
  GameManifest m;
  std::unique_ptr<ManifestAdapter> adapter;
  explicit Harness(const char* name) {
    const auto dir = fakes::test_data_dir() / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    journal = std::make_unique<UndoJournal>(dir / "journal");
    s = rig.services(*journal);
    m = fakes::load_refrender_for_tests();
    adapter = std::make_unique<ManifestAdapter>(s, m);
  }
  RunSpec spec() const {
    RunSpec r;
    r.game = "refrender";
    r.settings_delta = {{"render_scale", json::Value(0.5)}};
    r.warmup = 60;
    r.measure = 2100;
    r.capture = "inproc";
    return r;
  }
  json::Value run(const RunSpec& r) {
    RunContext rc;
    rc.capture_mode = r.capture == "etw" ? CaptureMode::Etw : CaptureMode::Inproc;
    rc.run_dir = std::filesystem::path(L"C:/fake/runs/gates/run_000");
    rc.env_at_sweep_start = rig.telemetry->env;
    rc.config_id = "c01";
    Orchestrator o(s, *adapter);
    auto out = o.run_once(r, rc);
    if (!out) throw std::runtime_error("run_once: " + to_string(out.error()));
    return std::move(*out);
  }
};

bool has_failure(const json::Value& summary, std::string_view gate) {
  const json::Value* f = summary.find("gates")->find("failures");
  for (const json::Value& e : *f->as_array())
    if (*e.find("gate")->as_string() == gate) return true;
  return false;
}
bool valid(const json::Value& summary) { return summary.find("valid")->as_bool() == std::optional<bool>(true); }

}  // namespace

VI_TEST(gates_clean_input_is_valid) {
  const GateResult r = evaluate_gates(clean());
  VI_CHECK(r.valid);
  VI_CHECK(r.failures.empty() && r.tags.empty());
}

VI_TEST(gates_each_gate_from_crafted_input) {
  auto fails = [](GateInput g, const char* gate) {
    const GateResult r = evaluate_gates(g);
    if (r.valid || !r.has_failure(gate)) std::fprintf(stderr, "    gate %s not triggered\n", gate);
    return !r.valid && r.has_failure(gate);
  };
  { GateInput g = clean(); g.capture_error = "session failed"; VI_CHECK(fails(g, "capture")); }
  { GateInput g = clean(); g.health.events_lost = 1; VI_CHECK(fails(g, "capture")); }
  { GateInput g = clean(); g.health.buffers_lost = 2; VI_CHECK(fails(g, "capture")); }
  { GateInput g = clean(); g.health.overflowed_presents = 1; VI_CHECK(fails(g, "capture")); }
  {
    GateInput g = clean();
    procctl::KnobOutcome k;
    k.knob = "priority";
    k.requested = "high";
    k.achieved = "normal";
    k.attempted = true;
    k.ok = false;
    g.knobs.push_back(k);
    VI_CHECK(fails(g, "knobs_achieved"));
  }
  { GateInput g = clean(); g.knob_error = "access_denied: x"; VI_CHECK(fails(g, "knobs_achieved")); }
  {
    GateInput g = clean();
    telemetry::PowerEvent e;
    e.qpc = 500;
    e.kind = telemetry::PowerEventKind::PowerSource;
    e.old_value = 0;
    e.new_value = 1;
    g.power_events.push_back(e);
    VI_CHECK(fails(g, "power_events"));
    // The initial notification and events outside the window are not changes.
    g.power_events[0].initial = true;
    VI_CHECK(evaluate_gates(g).valid);
    g.power_events[0].initial = false;
    g.power_events[0].qpc = 5000;
    VI_CHECK(evaluate_gates(g).valid);
  }
  {
    GateInput g = clean();
    telemetry::WindowSummary t;
    t.valid = false;
    t.invalid_reasons = {"emi does not cover the window"};
    g.telemetry = &t;
    VI_CHECK(fails(g, "telemetry"));
    telemetry::WindowSummary t2;
    t2.power_mode_changes = 1;
    g.telemetry = &t2;
    VI_CHECK(fails(g, "power_events"));
  }
  { GateInput g = clean(); g.telemetry_error = "no sampler"; VI_CHECK(fails(g, "telemetry")); }
  {
    GateInput g = clean();
    g.focus.clear();
    for (int i = 0; i < 100; ++i) g.focus.push_back({i, i != 50});  // 99 % exactly: passes
    VI_CHECK(evaluate_gates(g).valid);
    g.focus[10].target_foreground = false;  // 98 %: fails
    VI_CHECK(fails(g, "foreground"));
    g.focus.clear();
    VI_CHECK(fails(g, "foreground"));
  }
  { GateInput g = clean(); g.drift.push_back({"primary", "settings.json", "aa", "bb", ""}); VI_CHECK(fails(g, "settings_drift")); }
  {
    GateInput g = clean();
    EnvironmentInfo a, b;
    a.hags_enabled = true;
    b.hags_enabled = true;
    a.umd_version = b.umd_version = "1";
    a.refresh_hz = 60;
    b.refresh_hz = 100;
    g.env_at_sweep_start = a;
    g.env_now = b;
    VI_CHECK(fails(g, "environment"));
    b.refresh_hz = 60;
    b.hags_enabled = false;
    g.env_now = b;
    VI_CHECK(fails(g, "environment"));
    b.hags_enabled = true;
    b.umd_version = "2";
    g.env_now = b;
    VI_CHECK(fails(g, "environment"));
  }
  {
    GateInput g = clean();
    g.app_frames = 1999;  // ceil(19.99) = 20 tail frames: still enough
    VI_CHECK(evaluate_gates(g).valid);
    g.app_frames = 1901;  // ceil(19.01) = 20: the smallest n that passes (gates.h)
    VI_CHECK(evaluate_gates(g).valid);
    g.app_frames = 1900;  // 19 tail frames
    VI_CHECK(fails(g, "tail_frames"));
  }
  { GateInput g = clean(); g.frames_requested = 2100; g.frames_measured = 2000; VI_CHECK(fails(g, "frames_missing")); }
  { GateInput g = clean(); g.timed_out = true; VI_CHECK(fails(g, "process_exit")); }
  { GateInput g = clean(); g.exited_early = true; VI_CHECK(fails(g, "process_exit")); }
  { GateInput g = clean(); g.exit_code = 4u; VI_CHECK(fails(g, "process_exit")); }
}

VI_TEST(gates_tags_never_invalidate) {
  GateInput g = clean();
  g.fg_requested = true;
  g.fg_frames = 0;
  g.foreign_cpu_s = 5.0;
  g.null_foreign_cpu_s = 1.0;  // 5 > 2 * 1 + 0.5 -> noisy
  EnvironmentInfo e;
  e.wsl_vm_running = true;
  e.defender_cpu_s = 1.5;
  g.env_now = e;
  const GateResult r = evaluate_gates(g);
  VI_CHECK(r.valid);
  VI_CHECK(r.has_tag("fg_unverified"));
  VI_CHECK(r.has_tag("noisy"));
  VI_CHECK(r.has_tag("wsl_vm_running"));
  VI_CHECK(r.has_tag("defender_active"));
  g.fg_frames = 3;
  g.foreign_cpu_s = 2.4;
  const GateResult r2 = evaluate_gates(g);
  VI_CHECK(!r2.has_tag("fg_unverified") && !r2.has_tag("noisy"));
}

VI_TEST(gates_orchestrated_clean_run_is_valid) {
  Harness h("gates_clean");
  const json::Value s = h.run(h.spec());
  if (!valid(s)) std::fprintf(stderr, "%s\n", s.find("gates")->dump(2).c_str());
  VI_CHECK(valid(s));
  VI_CHECK(*s.find("capture_source")->as_string() == "inproc");
  VI_CHECK(!h.journal->has_pending());
  VI_CHECK(!h.rig.world.fs->exists(L"C:/fake/data/refrender/settings.json"));  // created for the run, removed after
  VI_CHECK_EQ(h.rig.launcher->launches.size(), 1u);
  VI_CHECK(h.rig.launcher->launches[0].find(L"--bench-frames 2100 --warmup-frames 60 --out C:/fake/runs/gates/run_000") !=
           std::wstring::npos);
  for (const char* f : {"frames.csv", "telemetry.jsonl", "env.json", "knobs.json", "settings_hashes.json", "summary.json"})
    VI_CHECK(h.rig.world.fs->exists(std::filesystem::path(L"C:/fake/runs/gates/run_000") / f));
  // The fake game read the planned settings at launch.
  VI_CHECK(*h.rig.world.runs.back().settings.find("render_scale")->as_double() == 0.5);
}

VI_TEST(gates_orchestrated_failures_from_crafted_fakes) {
  {
    Harness h("gates_capture");
    h.rig.capture->health.events_lost = 7;
    VI_CHECK(has_failure(h.run(h.spec()), "capture"));
  }
  {
    Harness h("gates_foreground");
    h.rig.procctl->foreground_is_game = false;
    VI_CHECK(has_failure(h.run(h.spec()), "foreground"));
  }
  {
    Harness h("gates_drift");
    auto fs = h.rig.world.fs;
    h.rig.world.on_game_exit = [fs](fakes::FakeRun&) {
      fs->put(L"C:/fake/data/refrender/settings.json", "{\"render_scale\": 1.0}");  // the game "clamps" it
    };
    const json::Value s = h.run(h.spec());
    VI_CHECK(has_failure(s, "settings_drift"));
    VI_CHECK(!h.journal->has_pending());
    VI_CHECK(!fs->exists(L"C:/fake/data/refrender/settings.json"));  // restored to "absent"
  }
  {
    Harness h("gates_knobs");
    h.rig.launcher->knob_fail = true;
    RunSpec r = h.spec();
    r.proc_knobs.priority = "above_normal";
    VI_CHECK(has_failure(h.run(r), "knobs_achieved"));
  }
  {
    Harness h("gates_env");
    EnvironmentInfo changed = h.rig.telemetry->env;
    changed.umd_version = "9.9.9.9";
    h.rig.telemetry->env_after = changed;
    // env_at_sweep_start is the first environment() answer; the run's own query returns the changed driver.
    (void)h.rig.telemetry->environment();
    VI_CHECK(has_failure(h.run(h.spec()), "environment"));
  }
  {
    Harness h("gates_power");
    auto tel = h.rig.telemetry;
    auto clock = h.rig.world.clock;
    h.rig.world.on_game_exit = [tel, clock](fakes::FakeRun& run) {
      telemetry::PowerEvent e;
      e.qpc = run.launch_qpc + clock->ms(2000);  // inside the measured frames
      e.kind = telemetry::PowerEventKind::EffectiveMode;
      e.old_value = 1;
      e.new_value = 0;
      tel->events.push_back(e);
    };
    VI_CHECK(has_failure(h.run(h.spec()), "power_events"));
  }
  {
    Harness h("gates_telemetry");
    h.rig.telemetry->start_fail = true;
    VI_CHECK(has_failure(h.run(h.spec()), "telemetry"));
  }
  {
    Harness h("gates_exit");
    h.rig.world.exit_code = 4;  // refrender: settings invalid
    VI_CHECK(has_failure(h.run(h.spec()), "process_exit"));
  }
  {
    Harness h("gates_tail");
    RunSpec r = h.spec();
    r.measure = 500;
    VI_CHECK(has_failure(h.run(r), "tail_frames"));
  }
  {
    Harness h("gates_missing");
    h.rig.world.inproc_rows_cap = 2050;
    VI_CHECK(has_failure(h.run(h.spec()), "frames_missing"));
  }
  {
    Harness h("gates_timeout");
    h.m.benchmark.timeout_s = 1.0;  // the fake benchmark takes far longer
    h.adapter = std::make_unique<ManifestAdapter>(h.s, h.m);
    const json::Value s = h.run(h.spec());
    VI_CHECK(has_failure(s, "process_exit"));
    VI_CHECK(!h.journal->has_pending());
  }
}

// ETW capture of a fixed-work run: the window is selected by provider frame id (config/games/refrender.json
// benchmark.window = app_frame_id), so it holds exactly frames [warmup, warmup + measure) although the capture lacks
// the run's final displayed present and reports post-roll frames after the window. "trailing_frames" (the last N app
// frames) is off by one on the same capture; a measured frame the capture lost is never replaced (frames_missing).
VI_TEST(etw_window_is_selected_by_frame_id) {
  auto start_of = [](const fakes::FakeRun& run, uint32_t id) -> uint64_t {
    for (const capture::FrameRecord& r : run.etw_records)
      if (r.app_frame_id == id) return r.present_start_qpc;
    throw std::runtime_error("frame " + std::to_string(id) + " not in the fake ETW view");
  };
  auto window = [](const json::Value& s, const char* k) { return s.find("window")->find(k)->as_uint64().value_or(0); };
  {
    Harness h("gates_etw_by_id");
    h.rig.capture->etw_available = true;
    RunSpec r = h.spec();
    r.capture = "etw";
    const json::Value s = h.run(r);
    VI_CHECK(*s.find("capture_source")->as_string() == "etw");
    VI_CHECK(*s.find("benchmark_window")->as_string() == "app_frame_id");  // the rule is recorded in summary.json
    const fakes::FakeRun& run = h.rig.world.runs.back();
    VI_CHECK_EQ(s.find("frames_measured")->as_uint64().value_or(0), uint64_t{2100});
    VI_CHECK_EQ(window(s, "qpc_begin"), start_of(run, 60));
    VI_CHECK_EQ(window(s, "qpc_end"), start_of(run, 60 + 2100 - 1) + 1);
    VI_CHECK(!has_failure(s, "frames_missing"));
  }
  {
    Harness h("gates_etw_trailing");
    h.rig.capture->etw_available = true;
    h.m.benchmark.window = "trailing_frames";
    h.adapter = std::make_unique<ManifestAdapter>(h.s, h.m);
    RunSpec r = h.spec();
    r.capture = "etw";
    const json::Value s = h.run(r);
    VI_CHECK(*s.find("benchmark_window")->as_string() == "trailing_frames");
    const fakes::FakeRun& run = h.rig.world.runs.back();
    // The last 2100 captured app frames are 63..2162 (2163, the final present, is not captured): the count is right,
    // the frames are not the measured 60..2159.
    VI_CHECK_EQ(s.find("frames_measured")->as_uint64().value_or(0), uint64_t{2100});
    VI_CHECK_EQ(window(s, "qpc_begin"), start_of(run, 63));
  }
  {
    Harness h("gates_etw_gap");
    h.rig.capture->etw_available = true;
    h.rig.world.etw_drop_ids = {1000};
    RunSpec r = h.spec();
    r.capture = "etw";
    const json::Value s = h.run(r);
    VI_CHECK_EQ(s.find("frames_measured")->as_uint64().value_or(0), uint64_t{2099});
    VI_CHECK(has_failure(s, "frames_missing"));
  }
}
