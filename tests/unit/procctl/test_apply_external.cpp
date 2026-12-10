// test_procctl_apply_external: every knob applied through T2/T3 equals the child's self-report and the "achieved"
// record; after restore the original state is back. Acts only on test-spawned children.
#include <cstdio>

#include "procctl_test_support.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/procctl.h"
#include "vi/runtime/topology.h"

using namespace vi::procctl;
using namespace vi::procctl::testing;
namespace rt = vi::runtime;

namespace {

constexpr uint32_t kExec = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
constexpr uint32_t kTimer = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;

std::vector<uint32_t> achieved_ids(const KnobOutcome* k) {
  auto ids = json_ids(k ? &k->achieved : nullptr);
  return ids.value_or(std::vector<uint32_t>{});
}

}  // namespace

VI_TEST(apply_external_all_knobs_match_self_report_and_restore) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const auto original_rep = c->request();
  VI_REQUIRE(original_rep.is_object());
  const ProcessState original = reported_state(original_rep);
  VI_REQUIRE(original.priority_class && original.default_cpu_sets && original.power_throttling && original.memory_priority);
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  vi::UndoJournal journal(fresh_dir(L"all_knobs"));

  KnobRequest req;
  req.cpu_sets = CpuSetChoice::EOnly;
  req.priority = PriorityChoice::AboveNormal;
  req.qos = QosChoice::Eco;
  req.timer_resolution = rt::TimerResolutionPolicy::AllowIgnore;
  req.memory_priority = MEMORY_PRIORITY_MEDIUM;
  const KnobResult r = apply(*id, req, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
  std::printf("%s\n", to_json(r).dump(2).c_str());
  VI_CHECK(r.all_ok());
  VI_CHECK_EQ(static_cast<int>(r.tier_used), static_cast<int>(Tier::T3_SetInformation));
  VI_CHECK(r.journal_id.has_value());
  VI_CHECK(journal.has_pending());
  VI_CHECK(same_values(r.before, original));

  const ProcessState self = reported_state(c->request());
  const auto& eff = rt::system_topology().efficiency_class().cpu_set_ids;
  // CPU sets (T2 knob, applied through the T3 handle)
  VI_CHECK(self.default_cpu_sets == eff);
  VI_CHECK(achieved_ids(r.find("cpu_sets")) == eff);
  // priority
  VI_CHECK(self.priority_class == static_cast<uint32_t>(ABOVE_NORMAL_PRIORITY_CLASS));
  VI_CHECK(r.find("priority")->achieved == vi::json::Value(static_cast<uint32_t>(ABOVE_NORMAL_PRIORITY_CLASS)));
  // QoS + timer resolution: EcoQoS and "may ignore timer requests"
  VI_REQUIRE(self.power_throttling.has_value());
  VI_CHECK_EQ(self.power_throttling->control_mask & (kExec | kTimer), kExec | kTimer);
  VI_CHECK_EQ(self.power_throttling->state_mask & (kExec | kTimer), kExec | kTimer);
  VI_CHECK(r.find("qos")->achieved == vi::json::Value("eco"));
  VI_CHECK(r.find("timer_resolution")->achieved == vi::json::Value("allow_ignore"));
  // memory priority
  VI_CHECK(self.memory_priority == static_cast<uint32_t>(MEMORY_PRIORITY_MEDIUM));
  VI_CHECK(r.find("memory_priority")->achieved == vi::json::Value(static_cast<uint32_t>(MEMORY_PRIORITY_MEDIUM)));
  for (const auto& k : r.knobs) VI_CHECK_EQ(static_cast<int>(k.tier_used), static_cast<int>(Tier::T3_SetInformation));
  VI_CHECK_EQ(static_cast<int>(r.find("cpu_sets")->tier_required), static_cast<int>(Tier::T2_SetLimited));

  // query_state (T1) agrees with the self-report.
  auto q = query_state(*id);
  VI_REQUIRE(q.has_value());
  VI_CHECK(same_values(*q, self));

  // Restore -> the original state is back, and the journal record is closed.
  auto back = restore(r, journal);
  VI_CHECK(back.has_value());
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(c->request()), original));
}

VI_TEST(apply_external_second_set_and_high_needs_explicit_flag) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const ProcessState original = reported_state(c->request());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  vi::UndoJournal journal(fresh_dir(L"second"));

  // HIGH without explicit_high: refused, nothing attempted, nothing journaled.
  KnobRequest high;
  high.priority = PriorityChoice::High;
  const KnobResult refused = apply(*id, high, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
  VI_CHECK(!refused.all_ok());
  VI_REQUIRE(refused.find("priority"));
  VI_CHECK(refused.find("priority")->error.code == Errc::invalid_request);
  VI_CHECK(!refused.find("priority")->attempted);
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(c->request()), original));

  // P-only via explicit IDs, HIGH with explicit_high, HighQoS, always honour timer resolution.
  const auto& perf = rt::system_topology().performance_class().cpu_set_ids;
  KnobRequest req;
  req.cpu_sets = CpuSetChoice::ExplicitIds;
  req.explicit_cpu_set_ids = perf;
  req.priority = PriorityChoice::High;
  req.explicit_high = true;
  req.qos = QosChoice::High;
  req.timer_resolution = rt::TimerResolutionPolicy::AlwaysHonor;
  const KnobResult r = apply(*id, req, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
  std::printf("%s\n", to_json(r).dump(2).c_str());
  VI_CHECK(r.all_ok());
  const ProcessState self = reported_state(c->request());
  VI_CHECK(self.default_cpu_sets == perf);
  VI_CHECK(self.priority_class == static_cast<uint32_t>(HIGH_PRIORITY_CLASS));
  VI_REQUIRE(self.power_throttling.has_value());
  VI_CHECK_EQ(self.power_throttling->control_mask & (kExec | kTimer), kExec | kTimer);
  VI_CHECK_EQ(self.power_throttling->state_mask & (kExec | kTimer), 0u);
  VI_CHECK(r.find("qos")->achieved == vi::json::Value("high"));
  VI_CHECK(r.find("timer_resolution")->achieved == vi::json::Value("always_honor"));

  // An unknown explicit CPU-set ID is refused before anything is opened.
  KnobRequest bad;
  bad.cpu_sets = CpuSetChoice::ExplicitIds;
  bad.explicit_cpu_set_ids = {0xFFFFFFF0u};
  const KnobResult rb = apply(*id, bad, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
  VI_CHECK(rb.find("cpu_sets") && rb.find("cpu_sets")->error.code == Errc::invalid_request);

  VI_CHECK(restore(r, journal).has_value());
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(c->request()), original));
}

VI_TEST(apply_external_anti_cheat_caps_at_t2) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const ProcessState original = reported_state(c->request());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  vi::UndoJournal journal(fresh_dir(L"anti_cheat"));

  KnobRequest req;
  req.cpu_sets = CpuSetChoice::POnly;
  req.priority = PriorityChoice::AboveNormal;
  req.qos = QosChoice::High;
  const KnobResult r = apply(*id, req, ApplyPolicy{Tier::T3_SetInformation, true, &journal});
  std::printf("%s\n", to_json(r).dump(2).c_str());
  VI_CHECK(!r.error.failed());
  VI_CHECK_EQ(static_cast<int>(r.tier_used), static_cast<int>(Tier::T2_SetLimited));
  VI_CHECK(r.find("cpu_sets")->ok);
  for (const char* k : {"priority", "qos"}) {
    VI_REQUIRE(r.find(k));
    VI_CHECK(!r.find(k)->attempted);
    VI_CHECK(r.find(k)->error.code == Errc::tier_cap);
  }
  const ProcessState self = reported_state(c->request());
  VI_CHECK(self.default_cpu_sets == rt::system_topology().performance_class().cpu_set_ids);
  VI_CHECK(self.priority_class == original.priority_class);
  VI_CHECK(self.power_throttling && original.power_throttling &&
           self.power_throttling->control_mask == original.power_throttling->control_mask &&
           self.power_throttling->state_mask == original.power_throttling->state_mask);
  // The journal records the anti-cheat cap, so even a restore never opens above T2.
  const auto pending = journal.pending();
  VI_REQUIRE(pending.size() == 1);
  VI_CHECK(json_u64(pending[0].before, "max_tier") == 2u);
  VI_CHECK(restore(r, journal).has_value());
  VI_CHECK(same_values(reported_state(c->request()), original));
}

VI_TEST(apply_external_access_denied_is_logged_not_retried) {
  // A child whose process DACL grants this user only the T2 rights: OpenProcess(T3) is denied — what an anti-cheat
  // ObRegisterCallbacks filter that strips PROCESS_SET_INFORMATION looks like from user mode.
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get(), {}, access_mask(Tier::T2_SetLimited));
  VI_REQUIRE(c);
  const ProcessState original = reported_state(c->request());
  auto id = identify(c->pid());  // T1 is granted
  VI_REQUIRE(id.has_value());
  auto t3 = open_process(*id, Tier::T3_SetInformation);
  VI_REQUIRE(!t3.has_value());  // the restriction is real
  VI_CHECK(t3.error().code == Errc::access_denied);
  vi::UndoJournal journal(fresh_dir(L"denied"));

  KnobRequest req;
  req.cpu_sets = CpuSetChoice::EOnly;
  req.priority = PriorityChoice::AboveNormal;
  const KnobResult r = apply(*id, req, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
  std::printf("%s\n", to_json(r).dump(2).c_str());
  // One OpenProcess(T3) attempt, denied: nothing attempted, nothing journaled, and NOT retried with T2 (the CPU sets,
  // which T2 would allow, stay untouched).
  VI_CHECK(r.error.code == Errc::access_denied);
  VI_REQUIRE(r.knobs.size() == 2);
  for (const auto& k : r.knobs) {
    VI_CHECK(!k.attempted);
    VI_CHECK(k.error.code == Errc::access_denied);
  }
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(c->request()), original));

  // The anti-cheat policy caps at T2, which this child grants: the CPU sets apply, the priority is tier-capped.
  const KnobResult ac = apply(*id, req, ApplyPolicy{Tier::T3_SetInformation, true, &journal});
  VI_CHECK(!ac.error.failed());
  VI_CHECK_EQ(static_cast<int>(ac.tier_used), static_cast<int>(Tier::T2_SetLimited));
  VI_CHECK(ac.find("cpu_sets") && ac.find("cpu_sets")->ok);
  VI_CHECK(ac.find("priority") && ac.find("priority")->error.code == Errc::tier_cap);
  VI_CHECK(reported_state(c->request()).default_cpu_sets == rt::system_topology().efficiency_class().cpu_set_ids);
  // The restore re-opens at the journaled cap (T2), which the child grants.
  VI_CHECK(restore(ac, journal).has_value());
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(c->request()), original));
}

VI_TEST(apply_external_requires_a_journal) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const ProcessState original = reported_state(c->request());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  KnobRequest req;
  req.priority = PriorityChoice::AboveNormal;
  const KnobResult r = apply(*id, req, ApplyPolicy{Tier::T3_SetInformation, false, nullptr});
  VI_CHECK(r.error.code == Errc::journal);
  VI_CHECK(!r.find("priority")->attempted);
  VI_CHECK(same_values(reported_state(c->request()), original));
}

VI_TEST(apply_external_restore_all_after_reopen) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const ProcessState original = reported_state(c->request());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  const auto dir = fresh_dir(L"reopen");
  {
    vi::UndoJournal journal(dir);
    KnobRequest req;
    req.cpu_sets = CpuSetChoice::All;
    req.qos = QosChoice::Eco;
    req.memory_priority = MEMORY_PRIORITY_LOW;
    const KnobResult r = apply(*id, req, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
    VI_CHECK(r.all_ok());
  }  // "vi_tune exits" without restoring
  VI_CHECK(!same_values(reported_state(c->request()), original));
  vi::UndoJournal journal(dir);
  VI_CHECK(journal.has_pending());
  register_process_state_restorer(journal);
  const auto results = journal.restore_all();
  VI_REQUIRE(results.size() == 1);
  VI_CHECK(results[0].ok);
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(c->request()), original));
}
