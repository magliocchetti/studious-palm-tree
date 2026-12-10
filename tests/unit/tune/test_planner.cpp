// Sweep planner: golden ofat / halving plans, block structure, budget, sweep journal (torn tail), resume.
// Golden files: tests/unit/tune/golden/plan_ofat.json and plan_halving.json (VI_TUNE_UPDATE_GOLDEN=1 rewrites them;
// review the diff).
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>

#include "tune_fakes.h"
#include "vi/core/fs.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/planner.h"
#include "vi/tune/report.h"
#include "vi/tune/orchestrator.h"
#include "vi/tune/sweep.h"

using namespace vi;
using namespace vi::tune;

namespace {

const std::filesystem::path kGoldenDir = std::filesystem::path(VI_TUNE_TEST_DIR) / "golden";

std::string without_cr(std::string s) {
  s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
  return s;
}

bool matches_golden(const char* name, const std::string& actual) {
  const auto path = kGoldenDir / name;
  const char* upd = std::getenv("VI_TUNE_UPDATE_GOLDEN");
  if (upd && std::string(upd) == "1") {
    std::error_code ec;
    std::filesystem::create_directories(kGoldenDir, ec);
    if (!vi::fs::atomic_write(path, actual)) return false;
    std::fprintf(stderr, "    golden %s rewritten (VI_TUNE_UPDATE_GOLDEN=1): review its diff\n", name);
  }
  auto g = vi::fs::read_file(path);
  if (!g) {
    std::fprintf(stderr, "    golden %s missing\n", name);
    return false;
  }
  const bool eq = without_cr(*g) == actual;
  if (!eq) std::fprintf(stderr, "    %s differs from the golden file; actual:\n%s\n", name, actual.c_str());
  return eq;
}

PlanRequest ofat_request() {
  PlanRequest r;
  r.kind = PlanKind::Ofat;
  r.axes = {{"render_scale", {json::Value(0.5), json::Value(0.75), json::Value(1.0)}}};
  r.baseline = {{"render_scale", json::Value(1.0)}};
  r.reps = 6;
  r.seed = 7;
  r.budget_min = 120;
  r.minutes_per_run = 2;
  return r;
}

PlanRequest halving_request() {
  PlanRequest r;
  r.kind = PlanKind::Halving;
  r.axes = {{"render_scale", {json::Value(0.5), json::Value(1.0)}},
            {"shading_iterations", {json::Value(0), json::Value(32), json::Value(64)}}};
  r.baseline = {{"render_scale", json::Value(1.0)}, {"shading_iterations", json::Value(32)}};
  r.reps = 6;
  r.seed = 11;
  r.budget_min = 100;
  r.minutes_per_run = 1;
  r.null_run = true;
  return r;
}

// Every block runs every listed configuration exactly once.
bool blocks_are_permutations(const SweepPlan& p, std::string_view phase, size_t configs) {
  std::map<uint32_t, std::multiset<std::string>> by_block;
  for (const PlannedRun& r : p.runs)
    if (r.phase == phase) by_block[r.block].insert(r.config_id);
  for (const auto& [b, ids] : by_block) {
    if (ids.size() != configs) return false;
    if (std::set<std::string>(ids.begin(), ids.end()).size() != configs) return false;
  }
  return !by_block.empty();
}

}  // namespace

VI_TEST(planner_golden_ofat) {
  auto p = make_plan(ofat_request());
  VI_REQUIRE(p.has_value());
  VI_CHECK_EQ(p->configs.size(), 3u);
  VI_CHECK(p->configs[0].baseline && p->configs[0].delta[0].second == json::Value(1.0));
  VI_CHECK_EQ(p->runs.size(), 18u);
  VI_CHECK(blocks_are_permutations(*p, "paired", 3));
  for (uint32_t i = 0; i < p->runs.size(); ++i) VI_CHECK_EQ(p->runs[i].index, i);
  VI_CHECK(matches_golden("plan_ofat.json", dump_canonical(p->to_json())));
  // Deterministic for a seed; a different seed changes the order, never the structure.
  VI_CHECK(dump_canonical(make_plan(ofat_request())->to_json()) == dump_canonical(p->to_json()));
  PlanRequest other = ofat_request();
  other.seed = 8;
  auto q = make_plan(other);
  VI_REQUIRE(q.has_value());
  VI_CHECK(dump_canonical(q->to_json()) != dump_canonical(p->to_json()));
  VI_CHECK(blocks_are_permutations(*q, "paired", 3));
  // JSON round trip.
  auto back = SweepPlan::from_json(p->to_json());
  VI_REQUIRE(back.has_value());
  VI_CHECK(dump_canonical(back->to_json()) == dump_canonical(p->to_json()));
}

VI_TEST(planner_golden_halving) {
  auto p = make_plan(halving_request());
  VI_REQUIRE(p.has_value());
  VI_CHECK_EQ(p->configs.size(), 6u);  // 2 x 3 grid; the baseline combination is c00
  VI_CHECK(p->awaiting_final);
  VI_CHECK_EQ(p->runs.size(), 7u);     // 1 null + 6 screening runs
  VI_CHECK(p->runs[0].phase == "null");
  // Screening objectives (oriented, larger is better); one candidate invalid (NaN).
  std::vector<std::pair<std::string, double>> screen = {
      {"c00", 50.0}, {"c01", 61.0}, {"c02", std::nan("")}, {"c03", 58.0}, {"c04", 40.0}, {"c05", 59.5}};
  auto fin = halving_final(*p, screen);
  VI_REQUIRE(fin.has_value());
  // 5 candidates -> keep ceil(5/3) = 2: c01 (61) and c05 (59.5); paired over baseline + 2 = 3 configs x 6 blocks.
  VI_CHECK_EQ(fin->size(), 18u);
  std::set<std::string> ids;
  for (const PlannedRun& r : *fin) ids.insert(r.config_id);
  VI_CHECK(ids == (std::set<std::string>{"c00", "c01", "c05"}));
  VI_CHECK(fin->front().index == 7u);
  VI_CHECK(!p->awaiting_final);
  VI_CHECK(blocks_are_permutations(*p, "paired", 3));
  VI_CHECK(matches_golden("plan_halving.json", dump_canonical(p->to_json())));
  // A tight budget shrinks the survivors (each config costs reps x minutes): 7 + 2 x 6 = 19 min fits baseline + 1.
  PlanRequest tight = halving_request();
  tight.budget_min = 20;
  auto t = make_plan(tight);
  VI_REQUIRE(t.has_value());
  auto tf = halving_final(*t, screen);
  VI_REQUIRE(tf.has_value());
  VI_CHECK_EQ(tf->size(), 12u);
}

VI_TEST(planner_budget_and_usage_errors) {
  PlanRequest r = ofat_request();
  r.budget_min = 30;  // 18 runs x 2 min = 36 > 30
  auto e = make_plan(r);
  VI_CHECK(!e.has_value() && e.error().exit == ExitCode::usage);
  r = ofat_request();
  r.reps = 1;
  VI_CHECK(!make_plan(r).has_value());
  // More blocks than the exact sign-flip test enumerates are refused up front (the report would fail after the runs).
  r = ofat_request();
  r.budget_min = 1e9;
  r.reps = kMaxReps + 1;
  auto big = make_plan(r);
  VI_CHECK(!big.has_value() && big.error().exit == ExitCode::usage);
  r.reps = kMaxReps;
  auto max_ok = make_plan(r);
  VI_REQUIRE(max_ok.has_value());
  json::Value pj = max_ok->to_json();
  pj["reps"] = kMaxReps + 1;  // a hand-edited sweep journal is refused on resume too
  VI_CHECK(!SweepPlan::from_json(pj).has_value());
  r = ofat_request();
  r.axes[0].values = {json::Value(1.0)};  // only the baseline value
  VI_CHECK(!make_plan(r).has_value());
  r = ofat_request();
  r.baseline.clear();
  VI_CHECK(!make_plan(r).has_value());
  PlanRequest g;
  g.kind = PlanKind::Grid;
  g.axes = {{"a", {}}, {"b", {}}};
  for (int i = 0; i < 10; ++i) {
    g.axes[0].values.push_back(json::Value(i));
    g.axes[1].values.push_back(json::Value(i));
  }
  g.baseline = {{"a", json::Value(0)}, {"b", json::Value(0)}};
  g.budget_min = 1e9;
  auto ge = make_plan(g);  // 100 > grid cap 64
  VI_CHECK(!ge.has_value());
}

VI_TEST(planner_sweep_journal_torn_tail) {
  fakes::FakeFileSystem fs;
  const std::filesystem::path dir = L"C:/fake/runs/journal";
  auto p = make_plan(ofat_request());
  VI_REQUIRE(p.has_value());
  json::Value ev = json::Value::object();
  ev["event"] = "plan";
  ev["plan"] = p->to_json();
  VI_REQUIRE(append_sweep_journal(fs, dir, ev).has_value());
  for (uint32_t i = 0; i < 3; ++i) {
    json::Value r = json::Value::object();
    r["event"] = "run";
    r["index"] = i;
    r["result"] = json::Value::object();
    VI_REQUIRE(append_sweep_journal(fs, dir, r).has_value());
  }
  // A crash in the middle of an append leaves a line without '\n'.
  const auto path = dir / std::string(kSweepJournalName);
  fs.put(path, *fs.read(path) + "{\"event\":\"run\",\"ind");
  auto st = read_sweep_journal(fs, dir);
  VI_REQUIRE(st.has_value());
  VI_CHECK(st->torn_tail);
  VI_CHECK_EQ(st->done.size(), 3u);
  VI_CHECK(st->next_run(*st->plan) == std::optional<uint32_t>(3u));
  // The next append drops the torn line first.
  json::Value r = json::Value::object();
  r["event"] = "run";
  r["index"] = 3;
  r["result"] = json::Value::object();
  VI_REQUIRE(append_sweep_journal(fs, dir, r).has_value());
  auto st2 = read_sweep_journal(fs, dir);
  VI_REQUIRE(st2.has_value());
  VI_CHECK(!st2->torn_tail);
  VI_CHECK(st2->next_run(*st2->plan) == std::optional<uint32_t>(4u));
  // A corrupt line in the middle is an error, not silently skipped.
  fs.put(path, "{\"event\":\"plan\"}\nnot json\n");
  VI_CHECK(!read_sweep_journal(fs, dir).has_value());
}

VI_TEST(planner_resume_continues_at_the_correct_run) {
  const auto data = fakes::test_data_dir() / "resume";
  std::error_code ec;
  std::filesystem::remove_all(data, ec);
  fakes::Rig rig;
  UndoJournal journal(data / "journal");
  Services s = rig.services(journal);
  ManifestAdapter adapter(s, fakes::load_refrender_for_tests());
  SweepSpec sp;
  sp.sweep_dir = L"C:/fake/runs/resume";
  sp.plan.kind = PlanKind::Ofat;
  sp.plan.axes = {{"render_scale", {json::Value(0.5), json::Value(1.0)}}};
  sp.plan.reps = 2;
  sp.plan.seed = 3;
  sp.plan.budget_min = 100;
  sp.plan.minutes_per_run = 1;
  sp.base.warmup = 10;
  sp.base.measure = 2050;
  sp.base.capture = "inproc";
  // First invocation: stop after 3 runs (Ctrl+C between runs).
  uint32_t done = 0;
  SweepRunner first(s, adapter);
  first.progress = [&](std::string_view m) {
    if (m.starts_with("run ")) ++done;
  };
  first.stop_requested = [&] { return done >= 3; };
  auto a = first.run(sp, false);
  VI_REQUIRE(a.has_value());
  VI_CHECK(a->stopped && !a->complete);
  VI_CHECK_EQ(a->runs_executed, 3u);
  VI_CHECK_EQ(rig.launcher->launches.size(), 3u);
  // A second fresh run in the same directory is refused; resuming continues at run index 3.
  SweepRunner again(s, adapter);
  VI_CHECK(!again.run(sp, false).has_value());
  // Resume first checks the undo journal: a pending entry refuses with exit pending_journal.
  auto id = journal.record("settings_file", "C:/fake/pending.json", json::Value::object(), json::Value::object());
  VI_REQUIRE(id.has_value());
  auto refused = again.run(sp, true);
  VI_CHECK(!refused.has_value() && refused.error().exit == ExitCode::pending_journal);
  VI_REQUIRE(journal.mark_restored(*id).has_value());
  auto b = again.run(sp, true);
  VI_REQUIRE(b.has_value());
  VI_CHECK(b->complete);
  VI_CHECK_EQ(b->runs_executed, 2u);  // 1 null + 2 configs x 2 blocks = 5 runs in total
  VI_CHECK_EQ(rig.launcher->launches.size(), 5u);
  auto st = read_sweep_journal(*rig.world.fs, sp.sweep_dir);
  VI_REQUIRE(st.has_value());
  VI_CHECK(st->done == (std::vector<uint32_t>{0, 1, 2, 3, 4}));  // every run exactly once, in plan order
  VI_CHECK(!st->next_run(*st->plan).has_value());
  // Nothing to resume in an empty directory.
  SweepSpec empty = sp;
  empty.sweep_dir = L"C:/fake/runs/empty";
  VI_CHECK(!again.run(empty, true).has_value());
}

VI_TEST(planner_process_knob_axes) {
  const auto data = fakes::test_data_dir() / "proc_axes";
  std::error_code ec;
  std::filesystem::remove_all(data, ec);
  fakes::Rig rig;
  UndoJournal journal(data / "journal");
  Services s = rig.services(journal);
  ManifestAdapter adapter(s, fakes::load_refrender_for_tests());
  SweepSpec sp;
  sp.sweep_dir = L"C:/fake/runs/proc";
  sp.plan.kind = PlanKind::Ofat;
  sp.plan.axes = {{"proc.priority", {json::Value("normal"), json::Value("above_normal")}}};
  sp.plan.reps = 2;
  sp.plan.seed = 5;
  sp.plan.budget_min = 100;
  sp.plan.minutes_per_run = 1;
  sp.base.warmup = 10;
  sp.base.measure = 2050;
  sp.base.capture = "inproc";
  // No baseline for a process knob unless the base run spec sets one.
  {
    SweepRunner r(s, adapter);
    auto e = r.run(sp, false);
    VI_CHECK(!e.has_value() && e.error().exit == ExitCode::usage);
  }
  sp.base.proc_knobs.priority = "normal";
  SweepRunner runner(s, adapter);
  auto out = runner.run(sp, false);
  VI_REQUIRE(out.has_value());
  VI_CHECK(out->complete);
  auto st = read_sweep_journal(*rig.world.fs, sp.sweep_dir);
  VI_REQUIRE(st.has_value());
  uint32_t above = 0;
  for (const json::Value& r : st->results) {
    const json::Value* pk = r.find("spec")->find("proc_knobs");
    const std::string cfg = *r.find("config_id")->as_string();
    if (cfg == "null") continue;
    const std::string pri = *pk->find("priority")->as_string();
    VI_CHECK(pri == (cfg == "c00" ? "normal" : "above_normal"));
    if (pri == "above_normal") ++above;
    VI_CHECK(r.find("valid")->as_bool() == std::optional<bool>(true));  // the fake applies and reads back the knob
  }
  VI_CHECK_EQ(above, 2u);
  // An illegal process-knob value is refused before anything runs.
  SweepSpec bad = sp;
  bad.sweep_dir = L"C:/fake/runs/proc_bad";
  bad.plan.axes = {{"proc.priority", {json::Value("normal"), json::Value("urgent")}}};
  SweepRunner r2(s, adapter);
  auto e2 = r2.run(bad, false);
  VI_CHECK(!e2.has_value() && e2.error().exit == ExitCode::usage);
  auto split = split_delta({{"render_scale", json::Value(0.5)}, {"proc.cpu_sets", json::Value("p")}}, ProcKnobs{});
  VI_REQUIRE(split.has_value());
  VI_CHECK(split->first.size() == 1u && split->second.cpu_sets == std::optional<std::string>("p"));
}
