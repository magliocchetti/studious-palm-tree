#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/core/timer.h"
#include "vi/runtime/thread_policy.h"
#include "vi/runtime/topology.h"

using namespace vi::runtime;

namespace {
// Runs fn on a fresh thread so per-thread policy changes never leak into the test runner thread.
template <class F>
void on_fresh_thread(F&& fn) {
  std::thread t(std::forward<F>(fn));
  t.join();
}
// VI_REQUIRE throws, which must not escape a std::thread: report and return instead.
#define T_REQUIRE(c)                                                       \
  do {                                                                     \
    if (!(c)) {                                                            \
      ::vi::test::report_failure(__FILE__, __LINE__, "REQUIRE " #c);       \
      return;                                                              \
    }                                                                      \
  } while (0)
std::vector<uint32_t> sorted(std::vector<uint32_t> v) {
  std::sort(v.begin(), v.end());
  return v;
}
}  // namespace

VI_TEST(policy_cpu_sets_read_back) {
  const Topology& t = system_topology();
  on_fresh_thread([&] {
    for (const auto& cls : t.classes) {
      VI_CHECK(set_thread_class(cls));
      VI_CHECK(sorted(get_thread_cpu_sets()) == sorted(cls.cpu_set_ids));
    }
    const uint32_t one[] = {t.cpu_sets.front().id};
    VI_CHECK(set_thread_cpu_sets(one));
    VI_CHECK(get_thread_cpu_sets() == std::vector<uint32_t>{t.cpu_sets.front().id});
    VI_CHECK(set_thread_cpu_sets({}));  // clear
    VI_CHECK(get_thread_cpu_sets().empty());
  });
}

VI_TEST(policy_qos_levels) {
  on_fresh_thread([] {
    int read_back = 0;
    for (QosLevel q : {QosLevel::Eco, QosLevel::High, QosLevel::Default}) {
      VI_CHECK(set_thread_qos(q));
      const auto back = get_thread_qos();
      if (back) {  // GetThreadInformation(ThreadPowerThrottling) may be unsupported on older builds
        VI_CHECK(*back == q);
        ++read_back;
      }
    }
    VI_INFO("thread QoS read-back supported: %s", read_back == 3 ? "yes" : "no");
  });
}

VI_TEST(policy_name_priority_composite) {
  on_fresh_thread([] {
    VI_CHECK(set_thread_name(L"vi.test.policy"));
    VI_CHECK(get_thread_name() == L"vi.test.policy");
    VI_CHECK(set_thread_priority(THREAD_PRIORITY_HIGHEST));
    VI_CHECK_EQ(get_thread_priority(), THREAD_PRIORITY_HIGHEST);

    const Topology& t = system_topology();
    ThreadPolicy p;
    p.name = L"vi.test.composite";
    p.efficiency_class = t.efficiency_class().efficiency_class;
    p.qos = QosLevel::Eco;
    p.priority = THREAD_PRIORITY_ABOVE_NORMAL;  // (below-normal + EcoQoS starves this thread on a busy machine)
    const PolicyResult r = apply_thread_policy(p);
    VI_CHECK(r.ok);
    VI_CHECK(sorted(get_thread_cpu_sets()) == sorted(t.efficiency_class().cpu_set_ids));
    VI_CHECK_EQ(get_thread_priority(), THREAD_PRIORITY_ABOVE_NORMAL);
    VI_CHECK(get_thread_name() == L"vi.test.composite");
    const auto q = get_thread_qos();
    if (q) VI_CHECK(*q == QosLevel::Eco);

    // Explicit ids win over the class selector.
    ThreadPolicy p2;
    p2.cpu_set_ids = {t.performance_class().cpu_set_ids.front()};
    p2.efficiency_class = t.efficiency_class().efficiency_class;
    VI_CHECK(apply_thread_policy(p2).ok);
    VI_CHECK(get_thread_cpu_sets() == p2.cpu_set_ids);
  });
}

VI_TEST(policy_mmcss_games_with_revert) {
  bool unavailable = false;
  uint32_t unavailable_error = 0;
  on_fresh_thread([&] {
    const int before = get_thread_priority();
    {
      MmcssScope mm(L"Games");
      if (!mm.active()) {  // MMCSS service disabled: reported as a skip below (VI_SKIP must not escape this thread)
        unavailable = true;
        unavailable_error = mm.error();
        return;
      }
      mm.revert();
      VI_CHECK(!mm.active());
    }
    {
      MmcssScope mm(L"Games");
      VI_CHECK(mm.active());
    }  // destructor reverts
    VI_CHECK_EQ(get_thread_priority(), before);
  });
  if (unavailable) VI_SKIP("MMCSS unavailable: AvSetMmThreadCharacteristicsW error " + std::to_string(unavailable_error));
}

VI_TEST(policy_process_power_throttling) {
  ProcessPowerPolicy p;
  p.execution_speed = QosLevel::High;
  p.timer_resolution = TimerResolutionPolicy::AlwaysHonor;
  VI_REQUIRE(set_process_power_policy(p));
  const auto s = get_process_power_throttling();
  if (!s) VI_SKIP("GetProcessInformation(ProcessPowerThrottling) unsupported on this OS build");
  VI_CHECK(s->control_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED);
  VI_CHECK(!(s->state_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED));
  if (s->control_mask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION)
    VI_CHECK(!(s->state_mask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION));
  // Back to system-managed so later tests in this process see default behaviour.
  VI_CHECK(set_process_power_policy({QosLevel::Default, TimerResolutionPolicy::SystemManaged}));
}

VI_TEST(policy_scoped_pin_each_processor_and_restore) {
  const Topology& t = system_topology();
  on_fresh_thread([&] {
    const uint32_t sel[] = {t.performance_class().cpu_set_ids.front()};
    T_REQUIRE(set_thread_cpu_sets(sel));
    GROUP_AFFINITY before{};
    T_REQUIRE(GetThreadGroupAffinity(GetCurrentThread(), &before));
    for (const auto& cs : t.cpu_sets) {
      ScopedPin pin(cs);
      VI_CHECK(pin.pinned());
      uint16_t g;
      uint8_t n;
      current_processor(g, n);
      VI_CHECK(g == cs.group && n == cs.logical_processor_index);
    }
    GROUP_AFFINITY after{};
    T_REQUIRE(GetThreadGroupAffinity(GetCurrentThread(), &after));
    VI_CHECK(after.Group == before.Group && after.Mask == before.Mask);
    VI_CHECK(get_thread_cpu_sets() == std::vector<uint32_t>{sel[0]});
  });
}

VI_TEST(policy_precise_sleep_never_early) {
  PreciseSleeper s;
  VI_CHECK(s.high_resolution());  // Windows 10 1803+ supports CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
  for (int64_t ns : {int64_t{0}, int64_t{50'000}, int64_t{1'000'000}, int64_t{3'000'000}}) {
    vi::Stopwatch sw;
    const int64_t over = s.sleep_ns(ns);
    const double el = sw.elapsed_ns();
    VI_CHECK(over >= 0);
    VI_CHECK(el >= static_cast<double>(ns));  // a pacing sleep must never return before its deadline
  }
  const int64_t deadline = vi::qpc_now() + vi::qpc_frequency() / 500;  // +2 ms
  VI_CHECK(precise_sleep_until_qpc(deadline) >= 0);
  VI_CHECK(vi::qpc_now() >= deadline);
  VI_CHECK(precise_sleep(100'000) >= 0);
}

// ---- process-level knobs that take a handle (Phase 1 wave 0) ----------------------------------------------------
// Each knob is changed on THIS process, read back, and restored to the exact value it had before, both through
// the nullptr ("current process") path and through a real handle from OpenProcess.

namespace {
// A real (non-pseudo) handle to this process with the access the knobs need.
struct SelfHandle {
  HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION |
                             PROCESS_SET_LIMITED_INFORMATION,
                         FALSE, GetCurrentProcessId());
  ~SelfHandle() {
    if (h) CloseHandle(h);
  }
};
}  // namespace

VI_TEST(policy_process_default_cpu_sets_round_trip) {
  const Topology& t = system_topology();
  SelfHandle self;
  VI_REQUIRE(self.h != nullptr);
  for (NativeHandle h : {NativeHandle{nullptr}, NativeHandle{self.h}}) {
    uint32_t err = 12345;
    const auto before = get_process_default_cpu_sets(h, &err);
    VI_REQUIRE(before.has_value());
    VI_CHECK_EQ(err, 0u);
    const std::vector<uint32_t>& e_ids = t.efficiency_class().cpu_set_ids;
    VI_CHECK(set_process_default_cpu_sets(e_ids, h, &err));
    VI_CHECK_EQ(err, 0u);
    const auto during = get_process_default_cpu_sets(h);
    VI_REQUIRE(during.has_value());
    VI_CHECK(sorted(*during) == sorted(e_ids));
    VI_CHECK(set_process_default_cpu_sets(*before, h));  // restore (empty = no default CPU sets)
    const auto after = get_process_default_cpu_sets(h);
    VI_REQUIRE(after.has_value());
    VI_CHECK(sorted(*after) == sorted(*before));
  }
  // An invalid id is reported through the out-parameter.
  uint32_t err = 0;
  const uint32_t bogus[] = {0xFFFFFFF0u};
  VI_CHECK(!set_process_default_cpu_sets(bogus, nullptr, &err));
  VI_CHECK(err != 0u);
}

VI_TEST(policy_process_power_throttling_handle_round_trip) {
  SelfHandle self;
  VI_REQUIRE(self.h != nullptr);
  const auto before = get_process_power_throttling(self.h);
  if (!before) VI_SKIP("GetProcessInformation(ProcessPowerThrottling) unsupported on this OS build");
  uint32_t err = 12345;
  VI_CHECK(set_process_power_throttling(self.h, {QosLevel::Eco, TimerResolutionPolicy::SystemManaged}, &err));
  VI_CHECK_EQ(err, 0u);
  const auto eco = get_process_power_throttling(self.h, &err);
  VI_REQUIRE(eco.has_value());
  VI_CHECK((eco->control_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);
  VI_CHECK((eco->state_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);
  // Exact restore of the journaled state.
  VI_CHECK(set_process_power_throttling_state(self.h, *before, &err));
  const auto after = get_process_power_throttling(nullptr);
  VI_REQUIRE(after.has_value());
  VI_CHECK_EQ(after->control_mask, before->control_mask);
  VI_CHECK_EQ(after->state_mask, before->state_mask);
}

VI_TEST(policy_priority_class_round_trip) {
  SelfHandle self;
  VI_REQUIRE(self.h != nullptr);
  for (NativeHandle h : {NativeHandle{nullptr}, NativeHandle{self.h}}) {
    uint32_t err = 12345;
    const auto before = get_priority_class(h, &err);
    VI_REQUIRE(before.has_value());
    VI_CHECK_EQ(err, 0u);
    VI_CHECK(set_priority_class(BELOW_NORMAL_PRIORITY_CLASS, h, &err));
    VI_CHECK(get_priority_class(h) == static_cast<uint32_t>(BELOW_NORMAL_PRIORITY_CLASS));
    VI_CHECK(set_priority_class(*before, h));
    VI_CHECK(get_priority_class(h) == *before);
  }
  uint32_t err = 0;
  VI_CHECK(!set_priority_class(0x7u, nullptr, &err));  // not a *_PRIORITY_CLASS value
  VI_CHECK(err != 0u);
}

VI_TEST(policy_process_memory_priority_round_trip) {
  SelfHandle self;
  VI_REQUIRE(self.h != nullptr);
  for (NativeHandle h : {NativeHandle{nullptr}, NativeHandle{self.h}}) {
    uint32_t err = 12345;
    const auto before = get_process_memory_priority(h, &err);
    VI_REQUIRE(before.has_value());
    VI_CHECK_EQ(err, 0u);
    VI_CHECK(*before <= kMemoryPriorityNormal);
    VI_CHECK(set_process_memory_priority(kMemoryPriorityLow, h, &err));
    VI_CHECK_EQ(err, 0u);
    VI_CHECK(get_process_memory_priority(h) == kMemoryPriorityLow);
    VI_CHECK(set_process_memory_priority(*before, h));
    VI_CHECK(get_process_memory_priority(h) == *before);
  }
}
