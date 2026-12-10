// test_procctl_shaper: allow-list mode, so only test-spawned children can ever be shaped; the dry-run plan equals the
// applied changes; restore gives back the originals; an ancestor of the target never appears in the plan.
//
// Process tree built by the test (all inside one KILL_ON_JOB_CLOSE job):
//   test ─┬─ A (procctl_dummy)  ── B (procctl_dummy, the TARGET) ── D (procctl_dummy)
//         ├─ C (procctl_dummy)            <- the only process that may be shaped
//         └─ V (vi_procctl_child)         <- "vi_*" name exclusion
#include <cstdio>

#include "procctl_test_support.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/shaper.h"
#include "vi/runtime/topology.h"

using namespace vi::procctl;
using namespace vi::procctl::testing;
namespace rt = vi::runtime;

namespace {

const ShapeExclusion* exclusion_for(const ShapePlan& p, uint32_t pid) {
  for (const auto& x : p.excluded)
    if (x.pid == pid) return &x;
  return nullptr;
}

bool planned(const ShapePlan& p, uint32_t pid) {
  for (const auto& e : p.entries)
    if (e.identity.pid == pid) return true;
  return false;
}

// Waits for a child of `parent_pid` with the given image to appear (Toolhelp, no handles).
std::optional<ProcessIdentity> child_of(uint32_t parent_pid, const wchar_t* image) {
  auto r = wait_for_process(
      [&](const ProcessInfo& p) {
        return p.parent_pid == parent_pid && _wcsicmp(p.identity.image_name.c_str(), image) == 0;
      },
      std::chrono::seconds(30));
  if (!r) return std::nullopt;
  return *r;
}

}  // namespace

VI_TEST(shaper_builtin_exclusions) {
  for (const wchar_t* n : {L"explorer.exe", L"EXPLORER.EXE", L"dwm.exe", L"csrss.exe", L"ctfmon.exe",
                           L"TextInputHost.exe", L"conhost.exe", L"OpenConsole.exe", L"WindowsTerminal.exe",
                           L"sihost.exe", L"audiodg.exe", L"System", L"BEService_x64.exe", L"EasyAntiCheat_EOS.exe",
                           L"start_protected_game.exe", L"PresentMon-2.6.1-x64.exe", L"vi_tune.exe"})
    VI_CHECK(builtin_exclusion(n).has_value());
  VI_CHECK(*builtin_exclusion(L"BEService.exe") == "anti-cheat");
  VI_CHECK(*builtin_exclusion(L"start_protected_game.exe") == "anti-cheat");
  VI_CHECK(*builtin_exclusion(L"vi_procctl_child.exe") == "vi_* tool");
  for (const wchar_t* n : {L"procctl_dummy.exe", L"notepad.exe", L"steam.exe", L"explorer2.exe"})
    VI_CHECK(!builtin_exclusion(n).has_value());
}

VI_TEST(shaper_exclusion_chains_survive_unreadable_create_times) {
  auto info = [](uint32_t pid, uint32_t parent, uint64_t ct) {
    ProcessInfo p;
    p.identity.pid = pid;
    p.identity.create_time = ct;
    p.parent_pid = parent;
    return p;
  };
  // launcher 10 -> bootstrapper 20 -> GAME 30 (protected: create_time unreadable = 0) -> helper 40 -> 50
  // 60 is unrelated; 70 claims parent 10 but 10 started after it (PID reuse), so 70 is not 10's child.
  const std::vector<ProcessInfo> snap = {info(10, 1, 100), info(20, 10, 200), info(30, 20, 0), info(40, 30, 400),
                                         info(50, 40, 500), info(60, 1, 600), info(70, 10, 50), info(1, 0, 1)};
  ProcessIdentity game;
  game.pid = 30;
  game.create_time = 300;  // known to the caller (e.g. from the launch), unknown in the snapshot
  const auto anc = exclusion_ancestors(game, snap);
  VI_CHECK((anc == std::vector<uint32_t>{20, 10, 1}));
  const auto desc = exclusion_descendants(game, snap);
  VI_CHECK((desc == std::vector<uint32_t>{40, 50}));
  // The validated API, by contrast, cannot see through the unknown create_time.
  VI_CHECK(ancestors(game, snap).empty());
  // A provably later parent still breaks the chain (PID reuse).
  ProcessIdentity p70;
  p70.pid = 70;
  p70.create_time = 50;
  VI_CHECK(exclusion_ancestors(p70, snap).empty());
  ProcessIdentity launcher;
  launcher.pid = 10;
  launcher.create_time = 100;
  const auto ldesc = exclusion_descendants(launcher, snap);
  VI_CHECK((ldesc == std::vector<uint32_t>{20, 30, 40, 50}));  // 70 is not among them
  // A snapshot entry that is provably another process: no chain at all.
  ProcessIdentity stale = launcher;
  stale.create_time = 99;
  VI_CHECK(exclusion_ancestors(stale, snap).empty());
  VI_CHECK(exclusion_descendants(stale, snap).empty());
}

VI_TEST(shaper_allow_list_plan_equals_applied_and_restore_gives_back_originals) {
  TestJob job;
  auto a = Child::spawn(dummy_exe(), job.get());
  auto c = Child::spawn(dummy_exe(), job.get());
  auto v = Child::spawn(child_exe(), job.get());
  VI_REQUIRE(a && c && v);
  const auto a_rep = a->request("spawn");  // A spawns B, which spawns D at start
  const auto b_pid = json_u64(a_rep, "spawned_pid");
  VI_REQUIRE(b_pid && *b_pid != 0);
  auto target = identify(static_cast<uint32_t>(*b_pid));
  VI_REQUIRE(target.has_value());
  auto d = child_of(target->pid, L"procctl_dummy.exe");
  VI_REQUIRE(d.has_value());
  VI_REQUIRE(v->request().is_object());
  const auto c_rep = c->request();
  VI_REQUIRE(c_rep.is_object());
  const ProcessState c_original = reported_state(c_rep);
  auto d_before = query_state(*d);
  VI_REQUIRE(d_before.has_value());
  auto a_id = identify(a->pid());
  VI_REQUIRE(a_id.has_value());
  auto a_before = query_state(*a_id);
  VI_REQUIRE(a_before.has_value());

  vi::UndoJournal journal(fresh_dir(L"shaper"));
  BackgroundShaper shaper(journal);
  ShaperConfig cfg;
  cfg.eco_qos = true;
  cfg.efficiency_cpu_sets = true;
  cfg.below_normal_priority = true;
  cfg.low_memory_priority = true;
  cfg.allow_own_descendants = true;  // the children ARE this test's descendants
  cfg.allow_pids = std::vector<uint32_t>{a->pid(), target->pid, c->pid(), d->pid, v->pid(), GetCurrentProcessId()};

  const ShapePlan plan = shaper.plan(*target, cfg);
  std::printf("plan: %s\n%s", to_json(plan).dump(2).c_str(), describe(plan).c_str());
  // Only C is planned; every other allow-listed process is excluded, each for its own reason.
  VI_REQUIRE(plan.entries.size() == 1);
  VI_CHECK_EQ(plan.entries[0].identity.pid, c->pid());
  VI_CHECK(!planned(plan, a->pid()));  // the ancestor of the target never appears in the plan
  VI_REQUIRE(exclusion_for(plan, a->pid()));
  VI_CHECK(exclusion_for(plan, a->pid())->reason.find("ancestor of target") != std::string::npos);
  VI_REQUIRE(exclusion_for(plan, target->pid));
  VI_CHECK(exclusion_for(plan, target->pid)->reason == "target");
  VI_REQUIRE(exclusion_for(plan, d->pid));
  VI_CHECK(exclusion_for(plan, d->pid)->reason == "descendant of target");
  VI_REQUIRE(exclusion_for(plan, v->pid()));
  VI_CHECK(exclusion_for(plan, v->pid())->reason == "vi_* tool");
  VI_REQUIRE(exclusion_for(plan, GetCurrentProcessId()));
  VI_CHECK(exclusion_for(plan, GetCurrentProcessId())->reason == "own process");
  VI_CHECK(plan.not_allow_listed > 0);  // everything else on the machine was never considered

  // The plan had no side effects.
  VI_CHECK(same_values(reported_state(c->request()), c_original));
  const ShapeEntry& e = plan.entries[0];
  VI_CHECK(same_values(e.before, c_original));
  const auto& eff = rt::system_topology().efficiency_class().cpu_set_ids;
  VI_CHECK(e.intended.default_cpu_sets == eff);
  VI_CHECK(e.intended.priority_class == static_cast<uint32_t>(BELOW_NORMAL_PRIORITY_CLASS));
  VI_CHECK(e.intended.memory_priority == static_cast<uint32_t>(MEMORY_PRIORITY_LOW));
  VI_REQUIRE(e.intended.power_throttling.has_value());
  VI_CHECK((e.intended.power_throttling->control_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);
  VI_CHECK((e.intended.power_throttling->state_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);

  // Apply: the dry-run plan equals the applied changes (read back by procctl AND self-reported by the child).
  const auto applied = shaper.apply(plan);
  VI_REQUIRE(applied.size() == 1);
  if (applied[0].error.failed()) std::printf("apply error: %s\n", to_string(applied[0].error).c_str());
  VI_CHECK(!applied[0].error.failed());
  VI_CHECK(applied[0].journal_id.has_value());
  VI_CHECK(same_values(applied[0].achieved, e.intended));
  const ProcessState c_now = reported_state(c->request());
  VI_CHECK(c_now.default_cpu_sets == e.intended.default_cpu_sets);
  VI_CHECK(c_now.priority_class == e.intended.priority_class);
  VI_CHECK(c_now.memory_priority == e.intended.memory_priority);
  VI_REQUIRE(c_now.power_throttling.has_value());
  VI_CHECK_EQ(c_now.power_throttling->control_mask, e.intended.power_throttling->control_mask);
  VI_CHECK_EQ(c_now.power_throttling->state_mask, e.intended.power_throttling->state_mask);
  // Nobody else was touched.
  auto d_after = query_state(*d);
  VI_REQUIRE(d_after.has_value());
  VI_CHECK(same_values(*d_after, *d_before));
  auto a_after = query_state(*a_id);
  VI_REQUIRE(a_after.has_value());
  VI_CHECK(same_values(*a_after, *a_before));
  VI_CHECK_EQ(journal.pending().size(), static_cast<size_t>(1));

  // Restore gives back the originals and closes the journal record.
  const auto restored = shaper.restore();
  VI_REQUIRE(restored.size() == 1);
  VI_CHECK(!restored[0].error.failed());
  VI_CHECK(restored[0].outcome == RestoreOutcome::Restored);
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(c->request()), c_original));
}

VI_TEST(shaper_excludes_processes_that_deny_access) {
  // Allow-listed children whose process DACL denies what the shaper needs: R2 grants only the T2 rights (no
  // PROCESS_SET_INFORMATION), R0 grants only SYNCHRONIZE (not even a T1 open). Both are excluded, untouched.
  TestJob job;
  auto r2 = Child::spawn(dummy_exe(), job.get(), {}, access_mask(Tier::T2_SetLimited));
  auto r0 = Child::spawn(dummy_exe(), job.get(), {}, static_cast<uint32_t>(SYNCHRONIZE));
  auto target_child = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(r2 && r0 && target_child);
  const ProcessState r2_original = reported_state(r2->request());
  const ProcessState r0_original = reported_state(r0->request());
  auto target = identify(target_child->pid());
  VI_REQUIRE(target.has_value());

  vi::UndoJournal journal(fresh_dir(L"shaper_denied"));
  BackgroundShaper shaper(journal);
  ShaperConfig cfg;
  cfg.below_normal_priority = true;
  cfg.low_memory_priority = true;
  cfg.allow_own_descendants = true;
  cfg.allow_pids = std::vector<uint32_t>{r2->pid(), r0->pid()};
  const ShapePlan plan = shaper.plan(*target, cfg);
  std::printf("plan: %s\n", to_json(plan).dump(2).c_str());
  VI_CHECK(plan.entries.empty());
  VI_REQUIRE(exclusion_for(plan, r2->pid()) && exclusion_for(plan, r0->pid()));
  VI_CHECK_EQ(exclusion_for(plan, r2->pid())->reason, std::string("not shapeable (access denied)"));
  VI_CHECK_EQ(exclusion_for(plan, r0->pid())->reason, std::string("not queryable (access denied)"));
  VI_CHECK(shaper.apply(plan).empty());
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(r2->request()), r2_original));
  VI_CHECK(same_values(reported_state(r0->request()), r0_original));
}

VI_TEST(shaper_apply_rederives_changes_from_the_current_state) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  auto target_child = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c && target_child);
  const ProcessState original = reported_state(c->request());
  VI_REQUIRE(original.priority_class == static_cast<uint32_t>(NORMAL_PRIORITY_CLASS));
  auto target = identify(target_child->pid());
  auto cid = identify(c->pid());
  VI_REQUIRE(target.has_value() && cid.has_value());
  vi::UndoJournal journal(fresh_dir(L"shaper_rederive"));
  BackgroundShaper shaper(journal);
  ShaperConfig cfg;
  cfg.efficiency_cpu_sets = false;
  cfg.below_normal_priority = true;
  cfg.allow_own_descendants = true;
  cfg.allow_pids = std::vector<uint32_t>{c->pid()};
  const ShapePlan plan = shaper.plan(*target, cfg);
  VI_REQUIRE(plan.entries.size() == 1);
  VI_CHECK(plan.entries[0].intended.priority_class == static_cast<uint32_t>(BELOW_NORMAL_PRIORITY_CLASS));
  VI_REQUIRE(plan.entries[0].intended.power_throttling.has_value());

  // Between plan() and apply() the process is raised to ABOVE_NORMAL (journaled, like every procctl change): the
  // "BELOW_NORMAL only from NORMAL" precondition no longer holds, so apply() leaves the priority alone.
  KnobRequest raise;
  raise.priority = PriorityChoice::AboveNormal;
  const KnobResult raised = apply(*cid, raise, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
  VI_REQUIRE(raised.all_ok());
  const auto applied = shaper.apply(plan);
  VI_REQUIRE(applied.size() == 1);
  VI_CHECK(!applied[0].error.failed());
  VI_CHECK(!applied[0].achieved.priority_class.has_value());
  VI_CHECK(applied[0].achieved.power_throttling.has_value());  // EcoQoS still applied
  const ProcessState now = reported_state(c->request());
  VI_CHECK(now.priority_class == static_cast<uint32_t>(ABOVE_NORMAL_PRIORITY_CLASS));
  VI_REQUIRE(now.power_throttling.has_value());
  VI_CHECK((now.power_throttling->state_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);

  // Undo in reverse order: the shaping, then the raise.
  const auto restored = shaper.restore();
  VI_REQUIRE(restored.size() == 1);
  VI_CHECK(!restored[0].error.failed());
  VI_CHECK(restore(raised, journal).has_value());
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(c->request()), original));
}

VI_TEST(shaper_restore_skips_exited_and_honours_launcher_images) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  auto target_child = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c && target_child);
  VI_REQUIRE(c->request().is_object());
  auto target = identify(target_child->pid());
  VI_REQUIRE(target.has_value());
  vi::UndoJournal journal(fresh_dir(L"shaper_exit"));
  BackgroundShaper shaper(journal);

  // The manifest's launcher images are never shaped.
  ShaperConfig launcher_cfg;
  launcher_cfg.allow_own_descendants = true;
  launcher_cfg.allow_pids = std::vector<uint32_t>{c->pid()};
  launcher_cfg.launcher_images = {L"PROCCTL_DUMMY"};
  const ShapePlan none = shaper.plan(*target, launcher_cfg);
  VI_CHECK(none.entries.empty());
  VI_REQUIRE(exclusion_for(none, c->pid()));
  VI_CHECK(exclusion_for(none, c->pid())->reason == "launcher image");

  // Shape C (EcoQoS only), then let it exit before restore(): the entry is skipped and the record closed.
  ShaperConfig cfg;
  cfg.efficiency_cpu_sets = false;
  cfg.allow_own_descendants = true;
  cfg.allow_pids = std::vector<uint32_t>{c->pid()};
  const ShapePlan plan = shaper.plan(*target, cfg);
  VI_REQUIRE(plan.entries.size() == 1);
  VI_CHECK(!plan.entries[0].intended.default_cpu_sets.has_value());
  const auto applied = shaper.apply(plan);
  VI_REQUIRE(applied.size() == 1 && !applied[0].error.failed());
  c->close_stdin();
  VI_CHECK(c->wait_exit(std::chrono::seconds(30)));
  c->close_process_handle();  // no handle may keep the exited process object alive
  const auto restored = shaper.restore();
  VI_REQUIRE(restored.size() == 1);
  VI_CHECK(!restored[0].error.failed());
  VI_CHECK(restored[0].outcome == RestoreOutcome::SkippedExited || restored[0].outcome == RestoreOutcome::SkippedPidReused);
  VI_CHECK(!journal.has_pending());
}
