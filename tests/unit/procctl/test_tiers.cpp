// test_procctl_tiers: the access tiers never contain a forbidden right, and a T1 handle cannot change anything
// (SetPriorityClass on it fails with ERROR_ACCESS_DENIED). Acts only on a test-spawned child.
#include <cstdio>

#include "procctl_test_support.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/procctl.h"
#include "vi/runtime/topology.h"

using namespace vi::procctl;
using namespace vi::procctl::testing;

// Compile-time: the forbidden list is exactly the six rights the spec names, and no tier contains any of them.
static_assert(kForbiddenAccess == (PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_CREATE_THREAD |
                                   PROCESS_DUP_HANDLE | PROCESS_SUSPEND_RESUME));
static_assert((access_mask(Tier::T3_SetInformation) & kForbiddenAccess) == 0);

VI_TEST(tiers_masks_are_exact_and_free_of_forbidden_rights) {
  VI_CHECK_EQ(access_mask(Tier::T0_NoHandle), 0u);
  VI_CHECK_EQ(access_mask(Tier::T1_QueryLimited), static_cast<uint32_t>(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE));
  VI_CHECK_EQ(access_mask(Tier::T2_SetLimited),
              static_cast<uint32_t>(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_SET_LIMITED_INFORMATION));
  VI_CHECK_EQ(access_mask(Tier::T3_SetInformation),
              static_cast<uint32_t>(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_SET_LIMITED_INFORMATION |
                                    PROCESS_SET_INFORMATION));
  const uint32_t forbidden[] = {PROCESS_VM_READ,       PROCESS_VM_WRITE,   PROCESS_VM_OPERATION,
                                PROCESS_CREATE_THREAD, PROCESS_DUP_HANDLE, PROCESS_SUSPEND_RESUME};
  for (Tier t : {Tier::T0_NoHandle, Tier::T1_QueryLimited, Tier::T2_SetLimited, Tier::T3_SetInformation}) {
    for (uint32_t bit : forbidden) VI_CHECK((access_mask(t) & bit) == 0);
    VI_CHECK((access_mask(t) & PROCESS_TERMINATE) == 0);
  }
}

VI_TEST(tiers_t1_and_t2_handles_cannot_set_what_they_do_not_grant) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const auto before = c->request();
  VI_REQUIRE(before.is_object());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());

  auto t1 = open_process(*id, Tier::T1_QueryLimited);
  VI_REQUIRE(t1.has_value());
  // T1 can read ...
  VI_CHECK(GetPriorityClass(t1->get()) != 0);
  // ... but not set: SetPriorityClass needs PROCESS_SET_INFORMATION (MS Learn).
  SetLastError(0);
  VI_CHECK(!SetPriorityClass(t1->get(), ABOVE_NORMAL_PRIORITY_CLASS));
  VI_CHECK_EQ(GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));
  // SetProcessDefaultCpuSets needs PROCESS_SET_LIMITED_INFORMATION (MS Learn).
  const auto& eff = vi::runtime::system_topology().efficiency_class().cpu_set_ids;
  std::vector<ULONG> ids(eff.begin(), eff.end());
  SetLastError(0);
  VI_CHECK(!SetProcessDefaultCpuSets(t1->get(), ids.data(), static_cast<ULONG>(ids.size())));
  VI_CHECK_EQ(GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));
  // SetProcessInformation needs PROCESS_SET_INFORMATION (MS Learn).
  MEMORY_PRIORITY_INFORMATION mpi{};
  mpi.MemoryPriority = MEMORY_PRIORITY_LOW;
  SetLastError(0);
  VI_CHECK(!SetProcessInformation(t1->get(), ProcessMemoryPriority, &mpi, sizeof mpi));
  VI_CHECK_EQ(GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));
  // No PROCESS_TERMINATE either.
  SetLastError(0);
  VI_CHECK(!TerminateProcess(t1->get(), 1));
  VI_CHECK_EQ(GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));

  auto t2 = open_process(*id, Tier::T2_SetLimited);
  VI_REQUIRE(t2.has_value());
  SetLastError(0);
  VI_CHECK(!SetPriorityClass(t2->get(), ABOVE_NORMAL_PRIORITY_CLASS));
  VI_CHECK_EQ(GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));

  // Nothing changed in the child.
  const auto after = c->request();
  VI_CHECK(same_values(reported_state(before), reported_state(after)));
}

VI_TEST(tiers_policy_cap_limits_what_apply_attempts) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const auto original = reported_state(c->request());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  vi::UndoJournal journal(fresh_dir(L"cap"));

  KnobRequest req;
  req.cpu_sets = CpuSetChoice::EOnly;
  req.priority = PriorityChoice::AboveNormal;
  const KnobResult r = apply(*id, req, ApplyPolicy{Tier::T2_SetLimited, false, &journal});
  std::printf("%s\n", to_json(r).dump(2).c_str());
  VI_CHECK(!r.error.failed());
  VI_CHECK_EQ(static_cast<int>(r.tier_used), static_cast<int>(Tier::T2_SetLimited));
  const auto* cpu = r.find("cpu_sets");
  const auto* prio = r.find("priority");
  VI_REQUIRE(cpu && prio);
  VI_CHECK(cpu->ok);
  VI_CHECK_EQ(static_cast<int>(cpu->tier_used), static_cast<int>(Tier::T2_SetLimited));
  VI_CHECK(!prio->attempted);
  VI_CHECK(prio->error.code == Errc::tier_cap);
  const auto now = reported_state(c->request());
  VI_CHECK(now.priority_class == original.priority_class);  // untouched
  VI_CHECK(now.default_cpu_sets == vi::runtime::system_topology().efficiency_class().cpu_set_ids);
  VI_CHECK(restore(r, journal).has_value());
  VI_CHECK(!journal.has_pending());
  VI_CHECK(same_values(reported_state(c->request()), original));
}

VI_TEST(tiers_no_debug_privilege_enabled) {
  // procctl never enables SeDebugPrivilege; the test process must not have it enabled either.
  HANDLE raw = nullptr;
  VI_REQUIRE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw));
  vi::UniqueHandle token(raw);
  LUID luid{};
  VI_REQUIRE(LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid));
  PRIVILEGE_SET ps{};
  ps.PrivilegeCount = 1;
  ps.Control = PRIVILEGE_SET_ALL_NECESSARY;
  ps.Privilege[0].Luid = luid;
  ps.Privilege[0].Attributes = 0;
  BOOL enabled = TRUE;
  VI_REQUIRE(PrivilegeCheck(token.get(), &ps, &enabled));
  VI_CHECK(!enabled);
}

VI_TEST(tiers_game_mode_query_uses_t1) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  VI_REQUIRE(c->request().is_object());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  auto gm = query_game_mode(*id);
  VI_REQUIRE(gm.has_value());
  std::printf("game mode (research evidence): %s\n", to_json(*gm).dump(0).c_str());
  // Every allocated-to-target set is also allocated.
  for (uint32_t s : gm->allocated_to_target_cpu_sets)
    VI_CHECK(std::find(gm->allocated_cpu_sets.begin(), gm->allocated_cpu_sets.end(), s) != gm->allocated_cpu_sets.end());
  const auto fg = foreground_pid();
  std::printf("foreground pid present: %s\n", fg ? "yes" : "no");
}
