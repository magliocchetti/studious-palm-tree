// test_capture_stale_sessions: the stale-ETW-session filter over INJECTED session lists and liveness answers.
// No real ETW session is queried or stopped here (stop_stale_sessions() itself is never called).
#include <map>
#include <set>
#include <string>
#include <vector>

#include "vi/capture/capture.h"
#include "vi/core/test.h"

using vi::capture::ProcessLiveness;
using vi::capture::StaleSessionDecision;

namespace {

const StaleSessionDecision* find(const std::vector<StaleSessionDecision>& plan, const std::wstring& name) {
  for (const auto& d : plan) {
    if (d.name == name) return &d;
  }
  return nullptr;
}

}  // namespace

VI_TEST(stale_name_and_liveness_filtering) {
  constexpr uint32_t own_pid = 1000;
  const std::vector<std::wstring> sessions = {
      L"VI-Capture-200",         // dead process            -> stop
      L"VI-Capture-300",         // live vi_* instance      -> keep
      L"VI-Capture-400",         // pid reused by a game    -> stop
      L"VI-Capture-500",         // liveness unknown        -> keep
      L"VI-Capture-1000",        // this pid, not ours      -> stop (left by an earlier process with this pid)
      L"VI-Capture-600",         // owned by this process   -> keep (even though "dead" below)
      L"VI-Capture-",            // no pid                  -> not ours
      L"VI-Capture-0",           // pid 0                   -> not ours
      L"VI-Capture-012",         // leading zero            -> not ours
      L"VI-Capture-12a",         // trailing text           -> not ours
      L"VI-Capture--5",          // sign                    -> not ours
      L"VI-Capture-+5",          // sign                    -> not ours
      L"VI-Capture-4294967296",  // > UINT32_MAX            -> not ours
      L"VI-Capture-200 ",        // trailing space          -> not ours
      L"vi-capture-200",         // different case          -> not ours
      L"Other-VI-Capture-200",   // prefix not at start     -> not ours
      L"NT Kernel Logger",
      L"PresentMon",
  };
  const std::map<uint32_t, ProcessLiveness> live = {
      {200, ProcessLiveness::NotRunning}, {300, ProcessLiveness::RunningOurs}, {400, ProcessLiveness::RunningOther},
      {500, ProcessLiveness::Unknown},    {600, ProcessLiveness::NotRunning},  {1000, ProcessLiveness::RunningOurs},
  };
  std::set<uint32_t> asked;
  auto liveness = [&](uint32_t pid) {
    asked.insert(pid);
    auto it = live.find(pid);
    return it == live.end() ? ProcessLiveness::NotRunning : it->second;
  };
  auto owned = [](std::wstring_view name) { return name == L"VI-Capture-600"; };

  const auto plan = vi::capture::plan_stale_sessions(sessions, vi::capture::kSessionPrefix, own_pid, liveness, owned);
  VI_CHECK_EQ(plan.size(), size_t{6});
  struct Expect {
    const wchar_t* name;
    uint32_t pid;
    bool stop;
  };
  for (const Expect& e : {Expect{L"VI-Capture-200", 200, true}, Expect{L"VI-Capture-300", 300, false},
                          Expect{L"VI-Capture-400", 400, true}, Expect{L"VI-Capture-500", 500, false},
                          Expect{L"VI-Capture-1000", 1000, true}, Expect{L"VI-Capture-600", 600, false}}) {
    const auto* d = find(plan, e.name);
    VI_REQUIRE(d != nullptr);
    VI_CHECK_EQ(d->pid, e.pid);
    VI_CHECK_EQ(d->stop, e.stop);
    VI_CHECK(!d->reason.empty());
  }
  // Liveness is asked only for well-formed foreign pids: never for the own pid or an owned session.
  VI_CHECK((asked == std::set<uint32_t>{200, 300, 400, 500}));
}

VI_TEST(stale_live_second_instance_is_never_stopped) {
  const std::vector<std::wstring> sessions = {L"VI-Capture-11", L"VI-Capture-12", L"VI-Capture-13"};
  auto all_live = [](uint32_t) { return ProcessLiveness::RunningOurs; };
  auto none_owned = [](std::wstring_view) { return false; };
  const auto plan = vi::capture::plan_stale_sessions(sessions, vi::capture::kSessionPrefix, 99, all_live, none_owned);
  VI_CHECK_EQ(plan.size(), size_t{3});
  for (const auto& d : plan) VI_CHECK(!d.stop);
}

VI_TEST(stale_missing_callbacks_are_conservative) {
  const std::vector<std::wstring> sessions = {L"VI-Capture-11", L"VI-Capture-99"};
  // No liveness probe: Unknown -> never stopped. The own-pid rule needs no probe.
  const auto plan = vi::capture::plan_stale_sessions(sessions, vi::capture::kSessionPrefix, 99, {}, {});
  VI_REQUIRE(plan.size() == 2);
  VI_CHECK(!find(plan, L"VI-Capture-11")->stop);
  VI_CHECK(find(plan, L"VI-Capture-99")->stop);
}

VI_TEST(stale_custom_prefix_and_empty_prefix) {
  const std::vector<std::wstring> sessions = {L"VI-Capture-11", L"Probe-11"};
  auto dead = [](uint32_t) { return ProcessLiveness::NotRunning; };
  auto plan = vi::capture::plan_stale_sessions(sessions, L"Probe-", 1, dead, {});
  VI_REQUIRE(plan.size() == 1);
  VI_CHECK(plan[0].name == L"Probe-11");
  VI_CHECK(plan[0].stop);
  // An empty prefix matches nothing (it would otherwise claim every numeric session name).
  plan = vi::capture::plan_stale_sessions(std::vector<std::wstring>{L"11"}, L"", 1, dead, {});
  VI_CHECK(plan.empty());
}

VI_TEST(capture_image_name_rule) {
  using vi::capture::is_capture_image_name;
  VI_CHECK(is_capture_image_name(L"vi_capture.exe"));
  VI_CHECK(is_capture_image_name(L"VI_TUNE.EXE"));
  VI_CHECK(is_capture_image_name(L"test_capture_live.exe"));
  VI_CHECK(!is_capture_image_name(L"vi_capture"));
  VI_CHECK(!is_capture_image_name(L"game.exe"));
  VI_CHECK(!is_capture_image_name(L"xvi_capture.exe"));
  VI_CHECK(!is_capture_image_name(L"vi_capture.exe.bak"));
  VI_CHECK(!is_capture_image_name(L"test_core.exe"));
  VI_CHECK(!is_capture_image_name(L""));
}
