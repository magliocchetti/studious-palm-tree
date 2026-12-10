// End-to-end sweep on fakes: plan -> null run -> 12 paired runs -> report.json, byte-equal to a golden file.
// Also: deterministic report regeneration from the sweep journal, state restored after every run, the opt-in
// (default OFF) power-mode / shaping steps, and the preflight refusals (pending journal, capture, elevation).
//
// Regenerating the golden file after an intended change: set VI_TUNE_UPDATE_GOLDEN=1 and run this test once, then
// review the diff of tests/unit/tune/golden/orchestrator_report.json before committing it.
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>

#include "tune_fakes.h"
#include "vi/core/fs.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/orchestrator.h"
#include "vi/tune/report.h"
#include "vi/tune/sweep.h"

using namespace vi;
using namespace vi::tune;

namespace {

const std::filesystem::path kGolden = std::filesystem::path(VI_TUNE_TEST_DIR) / "golden" / "orchestrator_report.json";
const std::filesystem::path kSweep = L"C:/fake/runs/golden";

std::string without_cr(std::string s) {
  s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
  return s;
}

bool update_golden() {
  const char* v = std::getenv("VI_TUNE_UPDATE_GOLDEN");
  return v && std::string(v) == "1";
}

struct Setup {
  fakes::Rig rig;
  std::unique_ptr<UndoJournal> journal;
  Services s;
  std::unique_ptr<ManifestAdapter> adapter;
  explicit Setup(const char* name) {
    const auto dir = fakes::test_data_dir() / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    journal = std::make_unique<UndoJournal>(dir / "journal");
    s = rig.services(*journal);
    adapter = std::make_unique<ManifestAdapter>(s, fakes::load_refrender_for_tests());
  }
};

SweepSpec golden_spec() {
  SweepSpec sp;
  sp.sweep_dir = kSweep;
  sp.plan.kind = PlanKind::Ofat;
  sp.plan.axes = {{"render_scale", {json::Value(0.5), json::Value(1.0)}}};
  sp.plan.reps = 6;
  sp.plan.seed = 20261210;
  sp.plan.budget_min = 600;
  sp.plan.minutes_per_run = 2;
  sp.base.game = "refrender";
  sp.base.warmup = 60;
  sp.base.measure = 2100;
  sp.base.capture = "inproc";
  sp.objective = Objective::Smoothness;
  sp.repro.git_commit = "0000000000000000000000000000000000000000";
  sp.repro.presentmon_commit = "fake-presentmon";
  sp.repro.driver = "1.2.3.4";
  sp.repro.os_build = "10.0.1.0";
  return sp;
}

}  // namespace

VI_TEST(orchestrator_golden_report) {
  Setup st("golden");
  SweepRunner runner(st.s, *st.adapter);
  auto out = runner.run(golden_spec(), false);
  if (!out) std::fprintf(stderr, "    sweep failed: %s\n", to_string(out.error()).c_str());
  VI_REQUIRE(out.has_value());
  VI_CHECK(out->complete);
  VI_CHECK_EQ(out->runs_executed, 13u);  // 1 null-workload run + 2 configurations x 6 paired blocks
  VI_CHECK(!out->report.all_invalid);
  VI_CHECK(out->report.best_config == "c01");  // render_scale 0.5 is significantly smoother in every block
  const std::string report = dump_canonical(out->report.json);
  // Written to the sweep directory, byte for byte.
  VI_CHECK(*st.rig.world.fs->read(kSweep / "report.json") == report);
  VI_CHECK(st.rig.world.fs->exists(kSweep / "report.md"));
  VI_CHECK(st.rig.world.fs->exists(kSweep / "results.csv"));
  if (update_golden()) {
    std::error_code ec;
    std::filesystem::create_directories(kGolden.parent_path(), ec);
    VI_REQUIRE(vi::fs::atomic_write(kGolden, report).has_value());
    std::fprintf(stderr, "    golden file rewritten (VI_TUNE_UPDATE_GOLDEN=1): review its diff\n");
  }
  auto golden = vi::fs::read_file(kGolden);
  VI_REQUIRE(golden.has_value());
  const bool equal = without_cr(*golden) == report;  // checkouts may convert line ends; the content must be identical
  if (!equal) {
    const std::string g = without_cr(*golden);
    size_t i = 0;
    while (i < g.size() && i < report.size() && g[i] == report[i]) ++i;
    std::fprintf(stderr, "    report.json differs from the golden file at byte %zu:\n    golden: %s\n    actual: %s\n", i,
                 g.substr(i > 80 ? i - 80 : 0, 160).c_str(), report.substr(i > 80 ? i - 80 : 0, 160).c_str());
  }
  VI_CHECK(equal);
  // The report regenerates deterministically from the sweep journal alone.
  auto again = report_from_journal(*st.rig.world.fs, kSweep, "refrender", Objective::Smoothness, std::nullopt,
                                   golden_spec().repro);
  VI_REQUIRE(again.has_value());
  VI_CHECK(dump_canonical(again->json) == report);
  // Every run restored its state: no pending journal entry, the settings file is gone again (it did not exist).
  VI_CHECK(!st.journal->has_pending());
  VI_CHECK(!st.rig.world.fs->exists(L"C:/fake/data/refrender/settings.json"));
  // Opt-in steps stayed OFF (OA-11).
  VI_CHECK_EQ(st.rig.procctl->power_applies, 0u);
  VI_CHECK_EQ(st.rig.procctl->shape_applies, 0u);
  // Thirteen run directories with every artifact.
  for (uint32_t i = 0; i < 13; ++i)
    for (const char* f : {"frames.csv", "telemetry.jsonl", "env.json", "knobs.json", "settings_hashes.json", "summary.json"})
      VI_CHECK(st.rig.world.fs->exists(kSweep / run_dir_name(i) / f));
  // The optimizer's answer: the best configuration, its evidence and the (read-only) WritePlan --apply would execute.
  auto best = optimizer_result(*st.adapter, out->report);
  VI_REQUIRE(best.has_value());
  VI_CHECK(best->config_id == "c01");
  VI_REQUIRE(best->settings.size() == 1u);
  VI_CHECK(best->settings[0].first == "render_scale" && best->settings[0].second == json::Value(0.5));
  VI_CHECK(!best->evidence.is_null());
  VI_CHECK_EQ(best->write_plan.writes(), 1u);
  VI_CHECK(!st.rig.world.fs->exists(L"C:/fake/data/refrender/settings.json"));  // planning wrote nothing
  // The null-workload run used the manifest's noise-floor configuration.
  VI_CHECK(*st.rig.world.runs.front().settings.find("object_count")->as_int64() == 1);
  VI_CHECK(*st.rig.world.runs.front().settings.find("shading_iterations")->as_int64() == 0);
}

VI_TEST(orchestrator_opt_in_power_and_shaping) {
  Setup st("optin");
  RunSpec r;
  r.game = "refrender";
  r.settings_delta = {{"render_scale", json::Value(0.75)}};
  r.warmup = 10;
  r.measure = 2100;
  r.capture = "inproc";
  r.power_mode = procctl::PowerMode::BestPerformance;
  r.shape_background = true;
  RunContext rc;
  rc.capture_mode = CaptureMode::Inproc;
  rc.run_dir = L"C:/fake/runs/optin/run_000";
  auto shown = [&](std::string_view what) {
    for (const std::string& m : st.rig.prompt->messages)
      if (m.find(what) != std::string::npos) return true;
    return false;
  };
  // The power-mode dry run must already be in front of the owner when the change is made.
  bool power_dry_run_before_apply = false;
  st.rig.procctl->on_power_apply = [&] {
    power_dry_run_before_apply = shown("power mode change (dry run)") && shown("power mode (AC): fake -> fake");
  };
  Orchestrator o(st.s, *st.adapter);
  auto s = o.run_once(r, rc);
  VI_REQUIRE(s.has_value());
  VI_CHECK_EQ(st.rig.procctl->power_applies, 1u);
  VI_CHECK_EQ(st.rig.procctl->power_restores, 1u);
  VI_CHECK_EQ(st.rig.procctl->shape_applies, 1u);
  VI_CHECK_EQ(st.rig.procctl->shape_restores, 1u);
  VI_CHECK(power_dry_run_before_apply);
  VI_CHECK(shown("background shaping (dry run)"));
  VI_CHECK(!st.journal->has_pending());
}

VI_TEST(orchestrator_preflight_refusals) {
  {
    Setup st("pre_pending");
    VI_REQUIRE(st.journal->record("settings_file", "C:/fake/x.json", json::Value::object(), json::Value::object()).has_value());
    Orchestrator o(st.s, *st.adapter);
    RunSpec r;
    r.capture = "inproc";
    auto p = o.preflight(r);
    VI_CHECK(!p.has_value() && p.error().exit == ExitCode::pending_journal);
    SweepRunner runner(st.s, *st.adapter);
    auto sw = runner.run(golden_spec(), false);
    VI_CHECK(!sw.has_value() && sw.error().exit == ExitCode::pending_journal);
    VI_CHECK(st.rig.launcher->launches.empty());
  }
  {
    Setup st("pre_capture");
    Orchestrator o(st.s, *st.adapter);
    RunSpec r;
    r.capture = "etw";  // the fake factory has no ETW privilege
    auto p = o.preflight(r);
    VI_CHECK(!p.has_value() && p.error().exit == ExitCode::capture_unavailable);
    VI_CHECK(p.error().message.find("fake owner action") != std::string::npos);
    r.capture = "auto";  // etw preferred, inproc fallback
    auto p2 = o.preflight(r);
    VI_REQUIRE(p2.has_value());
    VI_CHECK(p2->capture_mode == CaptureMode::Inproc);
    VI_CHECK(!p2->warnings.empty());
  }
  {
    Setup st("pre_elevated");
    st.rig.elevation->elevated = true;
    Orchestrator o(st.s, *st.adapter);
    RunSpec r;
    r.capture = "inproc";
    r.settings_delta = {{"render_scale", json::Value(0.5)}};
    r.measure = 2100;
    auto p = o.preflight(r);
    VI_CHECK(!p.has_value() && p.error().exit == ExitCode::elevated_launch);
    RunContext rc;
    rc.capture_mode = CaptureMode::Inproc;
    rc.run_dir = L"C:/fake/runs/elev/run_000";
    const uint64_t writes_before = st.rig.world.fs->writes;
    auto run = o.run_once(r, rc);
    VI_CHECK(!run.has_value() && run.error().exit == ExitCode::elevated_launch);
    VI_CHECK(st.rig.launcher->launches.empty());   // nothing launched while elevated
    VI_CHECK(!st.journal->has_pending());          // nothing journaled
    VI_CHECK_EQ(st.rig.world.fs->writes, writes_before);  // refused before any settings write
    VI_CHECK(!st.rig.world.fs->exists(L"C:/fake/data/refrender/settings.json"));
    VI_CHECK_EQ(st.rig.telemetry->starts, 0u);
    // An unknown elevation state counts as elevated (fail closed).
    st.rig.elevation->elevated = false;
    st.rig.elevation->fail = true;
    VI_CHECK(!o.preflight(r).has_value());
  }
}
