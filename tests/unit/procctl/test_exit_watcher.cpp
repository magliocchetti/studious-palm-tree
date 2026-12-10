// test_procctl_exit_watcher: the child's exit is detected without an open handle (Toolhelp polling, the anti-cheat
// mode), and with a held T1 handle (the other mode); timeouts and cancellation; snapshot / ancestors /
// wait_for_process on test-spawned children. No process the test did not create is ever opened (snapshots query details
// only for the test's own PIDs).
#include <cstdio>
#include <stop_token>

#include "procctl_test_support.h"
#include "vi/core/test.h"
#include "vi/procctl/procctl.h"

using namespace vi::procctl;
using namespace vi::procctl::testing;

namespace {
DWORD handle_count() {
  DWORD n = 0;
  GetProcessHandleCount(GetCurrentProcess(), &n);
  return n;
}
}  // namespace

VI_TEST(exit_watcher_detects_exit_without_an_open_handle) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  VI_REQUIRE(c->request().is_object());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  c->close_process_handle();  // the test itself keeps no handle to the child either

  ExitWatcher w(*id, WatchMode::PollToolhelp, std::chrono::milliseconds(50));
  VI_CHECK(!w.holds_handle());
  VI_CHECK(w.poll() == WatchStatus::Running);
  VI_CHECK(w.poll() == WatchStatus::Running);  // warm-up done: lazily created handles are in place
  const DWORD handles_before = handle_count();
  VI_CHECK(c->send("crash"));
  const WatchStatus s = w.wait(std::chrono::seconds(60));
  VI_CHECK(s == WatchStatus::Exited);
  VI_CHECK(!w.holds_handle());
  VI_CHECK(handle_count() <= handles_before);  // nothing was left open by the polls
  std::printf("exit detected after %llu polls\n", static_cast<unsigned long long>(w.polls()));
}

VI_TEST(exit_watcher_wait_handle_mode) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  VI_REQUIRE(c->request().is_object());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  ExitWatcher w(*id, WatchMode::WaitHandle);
  VI_CHECK(w.holds_handle());
  VI_CHECK(w.poll() == WatchStatus::Running);
  c->close_stdin();  // EOF: a normal exit
  VI_CHECK(w.wait(std::chrono::seconds(60)) == WatchStatus::Exited);
}

VI_TEST(exit_watcher_timeout_and_cancel) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  VI_REQUIRE(c->request().is_object());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  ExitWatcher w(*id, WatchMode::PollToolhelp, std::chrono::milliseconds(20));
  VI_CHECK(w.wait(std::chrono::milliseconds(100)) == WatchStatus::TimedOut);
  std::stop_source stop;
  stop.request_stop();
  VI_CHECK(w.wait(std::chrono::seconds(60), stop.get_token()) == WatchStatus::Cancelled);
  ExitWatcher wh(*id, WatchMode::WaitHandle, std::chrono::milliseconds(20));
  VI_CHECK(wh.wait(std::chrono::milliseconds(100)) == WatchStatus::TimedOut);
}

VI_TEST(exit_watcher_request_close_reaches_the_window) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const auto rep = c->request("window");
  const auto* win = rep.find("window");
  VI_REQUIRE(win && win->as_bool() && *win->as_bool());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  ExitWatcher w(*id, WatchMode::PollToolhelp, std::chrono::milliseconds(20));
  auto posted = request_close(*id);  // PostMessageW(WM_CLOSE): never TerminateProcess
  VI_REQUIRE(posted.has_value());
  VI_CHECK(*posted >= 1u);
  VI_CHECK(w.wait(std::chrono::seconds(60)) == WatchStatus::Exited);
  VI_REQUIRE(c->wait_exit(std::chrono::seconds(30)));
  DWORD code = 0;
  VI_CHECK(GetExitCodeProcess(c->process(), &code));
  VI_CHECK_EQ(code, static_cast<DWORD>(7));  // the child's WM_CLOSE handler ran
}

VI_TEST(exit_watcher_snapshot_ancestors_and_wait_for_process) {
  TestJob job;
  auto self = identify(GetCurrentProcessId());
  VI_REQUIRE(self.has_value());
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  VI_REQUIRE(c->request().is_object());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  VI_CHECK(_wcsicmp(id->image_name.c_str(), L"procctl_dummy.exe") == 0);

  // Details (T1 opens) ONLY for this test and its child: no other process on the machine gets a handle.
  auto snap = snapshot_processes(SnapshotOptions{.query_details = true, .detail_pids = std::vector<uint32_t>{self->pid, id->pid}});
  VI_REQUIRE(snap.has_value());
  const ProcessInfo* entry = nullptr;
  size_t detailed = 0;
  for (const auto& p : *snap) {
    if (p.identity.pid == id->pid) entry = &p;
    if (p.identity.create_time != 0 || !p.identity.image_path.empty()) {
      ++detailed;
      VI_CHECK(p.identity.pid == self->pid || p.identity.pid == id->pid);  // nothing else was opened
    }
  }
  VI_REQUIRE(entry);
  VI_CHECK_EQ(detailed, static_cast<size_t>(2));
  VI_CHECK_EQ(entry->parent_pid, static_cast<uint32_t>(GetCurrentProcessId()));
  VI_CHECK_EQ(entry->identity.create_time, id->create_time);

  const auto chain = ancestors(*id, *snap);
  VI_REQUIRE(!chain.empty());
  VI_CHECK_EQ(chain.front().pid, self->pid);
  VI_CHECK_EQ(chain.front().create_time, self->create_time);
  VI_CHECK_EQ(chain.size(), static_cast<size_t>(1));  // the test runner above us was not opened, so the walk stops
  // (The self-snapshotting ancestors(id) overload is not called here: it would open the test runner's own ancestors —
  // ctest, the shell — which existed before this test.)
  bool found = false;
  for (const auto& d : descendants(*self, *snap)) found = found || (d.pid == id->pid && d.create_time == id->create_time);
  VI_CHECK(found);

  const uint32_t me = GetCurrentProcessId();
  auto waited = wait_for_process(
      [&](const ProcessInfo& p) {
        return p.parent_pid == me && _wcsicmp(p.identity.image_name.c_str(), L"procctl_dummy.exe") == 0;
      },
      std::chrono::seconds(30));
  VI_REQUIRE(waited.has_value());
  VI_CHECK_EQ(waited->pid, id->pid);
  VI_CHECK_EQ(waited->create_time, id->create_time);

  auto none = wait_for_process(match_image_name(L"procctl_no_such_image_x.exe"), std::chrono::milliseconds(250),
                               std::chrono::milliseconds(50));
  VI_CHECK(!none.has_value() && none.error().code == Errc::timeout);
  std::stop_source stop;
  stop.request_stop();
  auto cancelled = wait_for_process(match_image_name(L"procctl_no_such_image_x.exe"), std::chrono::seconds(60),
                                    std::chrono::milliseconds(50), stop.get_token());
  VI_CHECK(!cancelled.has_value() && cancelled.error().code == Errc::cancelled);
}
