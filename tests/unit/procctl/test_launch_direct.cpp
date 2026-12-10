// test_procctl_launch_direct: pre-resume knobs appear in the child's FIRST report; the returned handle is T1 only;
// closing the job kills the child; a thread created after SetProcessDefaultCpuSets runs only inside the set (asserted);
// the initial thread's samples are printed as research evidence, not asserted.
#include <cstdio>

#include "procctl_test_support.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/launch.h"
#include "vi/runtime/topology.h"

using namespace vi::procctl;
using namespace vi::procctl::testing;
namespace rt = vi::runtime;

namespace {

LaunchPolicy policy_for(Pipes& p, vi::UndoJournal* journal) {
  LaunchPolicy pol;
  pol.journal = journal;
  pol.std_input = p.child_stdin();
  pol.std_output = p.child_stdout();
  pol.std_error = GetStdHandle(STD_ERROR_HANDLE);
  pol.create_no_window = true;
  return pol;
}

std::optional<vi::json::Value> request(Pipes& p, std::string_view cmd) {
  if (!p.send(cmd)) return std::nullopt;
  auto line = p.read_line(std::chrono::seconds(60));
  if (!line) return std::nullopt;
  auto v = vi::json::parse(*line);
  if (!v) return std::nullopt;
  return *v;
}

}  // namespace

VI_TEST(launch_direct_pre_resume_knobs_t1_handle_and_job_kill) {
  skip_if_elevated();  // launch_direct would refuse anyway; never launch from an elevated token
  vi::UndoJournal journal(fresh_dir(L"launch"));
  Pipes pipes;
  VI_REQUIRE(pipes.create());
  const auto& perf = rt::system_topology().performance_class().cpu_set_ids;

  KnobRequest req;
  req.cpu_sets = CpuSetChoice::POnly;
  req.priority = PriorityChoice::AboveNormal;
  req.qos = QosChoice::High;
  req.timer_resolution = rt::TimerResolutionPolicy::AlwaysHonor;
  req.memory_priority = MEMORY_PRIORITY_BELOW_NORMAL;
  auto launched = launch_direct(child_exe(), L"", bin_dir(), req, policy_for(pipes, &journal));
  pipes.close_child_ends();
  if (!launched) std::printf("launch_direct: %s\n", to_string(launched.error()).c_str());
  VI_REQUIRE(launched.has_value());
  std::printf("pre-resume knobs: %s\n", to_json(launched->knobs).dump(2).c_str());
  VI_CHECK(launched->knobs.all_ok());
  VI_CHECK(launched->identity.create_time != 0);
  VI_CHECK(launched->job.valid());

  // 1. The knobs were in place before the child's first instruction ran: its FIRST report shows them.
  auto first = request(pipes, "sample");
  VI_REQUIRE(first.has_value());
  const ProcessState s = reported_state(*first);
  VI_CHECK(s.default_cpu_sets == perf);
  VI_CHECK(s.priority_class == static_cast<uint32_t>(ABOVE_NORMAL_PRIORITY_CLASS));
  VI_REQUIRE(s.power_throttling.has_value());
  VI_CHECK((s.power_throttling->control_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) != 0);
  VI_CHECK((s.power_throttling->state_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) == 0);
  VI_CHECK((s.power_throttling->control_mask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION) != 0);
  VI_CHECK(s.memory_priority == static_cast<uint32_t>(MEMORY_PRIORITY_BELOW_NORMAL));
  // Research evidence (NOT asserted): does the process default retarget the initial thread?
  std::printf("initial thread (evidence, not asserted): %s\n", first->find("initial_thread")->dump(0).c_str());

  // 2. The returned handle is T1 only.
  HANDLE h = launched->process.get();
  VI_CHECK(GetPriorityClass(h) != 0);  // QUERY_LIMITED works
  SetLastError(0);
  VI_CHECK(!SetPriorityClass(h, NORMAL_PRIORITY_CLASS));
  VI_CHECK_EQ(GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));
  std::vector<ULONG> ids(perf.begin(), perf.end());
  SetLastError(0);
  VI_CHECK(!SetProcessDefaultCpuSets(h, ids.data(), static_cast<ULONG>(ids.size())));
  VI_CHECK_EQ(GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));
  SetLastError(0);
  VI_CHECK(!TerminateProcess(h, 1));  // the PROCESS_ALL_ACCESS creation handle is gone
  VI_CHECK_EQ(GetLastError(), static_cast<DWORD>(ERROR_ACCESS_DENIED));

  // 3. A thread created after SetProcessDefaultCpuSets runs only on processors inside the set.
  auto with_thread = request(pipes, "thread");
  VI_REQUIRE(with_thread.has_value());
  const auto* nt = with_thread->find("new_thread");
  VI_REQUIRE(nt);
  std::printf("new thread: %s\n", nt->dump(0).c_str());
  auto seen = json_ids(nt->find("cpu_sets_seen"));
  VI_REQUIRE(seen.has_value());
  VI_CHECK(!seen->empty());
  for (uint32_t id : *seen) VI_CHECK(std::find(perf.begin(), perf.end(), id) != perf.end());
  VI_CHECK(nt->find("unknown_processors") && nt->find("unknown_processors")->as_array() &&
           nt->find("unknown_processors")->as_array()->empty());
  // The default applies implicitly: the new thread has no explicit selection of its own.
  auto sel = json_ids(nt->find("selected_cpu_sets"));
  VI_CHECK(sel.has_value() && sel->empty());

  // Research evidence (NOT asserted; open question in the research digest): are process-default CPU sets inherited
  // by a child process? The launched child spawns a grandchild (inside the same job) and we read its state via T1.
  if (auto spawned = request(pipes, "spawn")) {
    if (auto gpid = json_u64(*spawned, "spawned_pid"); gpid && *gpid) {
      if (auto gid = identify(static_cast<uint32_t>(*gpid))) {
        if (auto gs = query_state(*gid))
          std::printf("grandchild state (evidence, not asserted): %s\n", to_json(*gs).dump(0).c_str());
      }
    }
  }

  // 4. Closing the job kills the child (the T1 handle has SYNCHRONIZE, so it can wait).
  launched->job.reset();
  VI_CHECK_EQ(WaitForSingleObject(h, 30000), static_cast<DWORD>(WAIT_OBJECT_0));

  // The journaled pre-resume change died with the process: restore skips it and closes the record.
  VI_CHECK(journal.has_pending());
  VI_CHECK(restore(launched->knobs, journal).has_value());
  VI_CHECK(!journal.has_pending());
}

VI_TEST(launch_direct_without_knobs_and_refusals) {
  skip_if_elevated();
  // No knobs: no journal needed.
  Pipes pipes;
  VI_REQUIRE(pipes.create());
  auto launched = launch_direct(child_exe(), L"", bin_dir(), KnobRequest{}, policy_for(pipes, nullptr));
  pipes.close_child_ends();
  VI_REQUIRE(launched.has_value());
  auto rep = request(pipes, "report");
  VI_REQUIRE(rep.has_value());
  VI_CHECK(json_u64(*rep, "pid") == static_cast<uint64_t>(launched->identity.pid));
  pipes.close_stdin();  // EOF: the child exits by itself
  VI_CHECK_EQ(WaitForSingleObject(launched->process.get(), 30000), static_cast<DWORD>(WAIT_OBJECT_0));

  // Knobs without a journal: refused before anything is created.
  KnobRequest req;
  req.priority = PriorityChoice::AboveNormal;
  auto no_journal = launch_direct(child_exe(), L"", bin_dir(), req, LaunchPolicy{});
  VI_REQUIRE(!no_journal.has_value());
  VI_CHECK(no_journal.error().code == Errc::journal);

  // Kernel anti-cheat titles are never launched directly.
  LaunchPolicy ac;
  ac.kernel_anti_cheat = true;
  auto refused = launch_direct(child_exe(), L"", bin_dir(), KnobRequest{}, ac);
  VI_REQUIRE(!refused.has_value());
  VI_CHECK(refused.error().code == Errc::refused);

  // A missing executable is a plain Win32 error whose text carries the file name only.
  auto missing = launch_direct(bin_dir() / L"does_not_exist_procctl.exe", L"", bin_dir(), KnobRequest{}, LaunchPolicy{});
  VI_REQUIRE(!missing.has_value());
  VI_CHECK(missing.error().message.find("does_not_exist_procctl.exe") != std::string::npos);
  VI_CHECK(missing.error().message.find(":\\") == std::string::npos);
}
