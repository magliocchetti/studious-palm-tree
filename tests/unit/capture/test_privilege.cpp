// test_capture_privilege: the live-capture privilege report is internally consistent (level None iff neither
// elevated nor a Performance Log Users member; owner_action non-empty iff None), stable across calls, and a
// refused real-time start maps ERROR_ACCESS_DENIED to the documented error with an owner action.
#include <cstdio>
#include <string>

#include "vi/capture/capture.h"
#include "vi/core/test.h"

using vi::capture::CapturePrivilege;

VI_TEST(privilege_report_is_consistent) {
  const auto r = vi::capture::probe_capture_privilege();
  std::printf("    level=%s elevated=%d perf_log_users_member=%d admin_deny_only=%d query_error=%u\n",
              vi::capture::to_string(r.level), r.elevated ? 1 : 0, r.perf_log_users_member ? 1 : 0,
              r.admin_deny_only ? 1 : 0, r.query_error);
  VI_CHECK_EQ(r.query_error, 0u);  // every token query succeeds for the process's own token
  const bool none = r.level == CapturePrivilege::None;
  VI_CHECK_EQ(none, !r.elevated && !r.perf_log_users_member);
  if (r.elevated) {
    VI_CHECK(r.level == CapturePrivilege::Elevated);
  } else if (r.perf_log_users_member) {
    VI_CHECK(r.level == CapturePrivilege::PerfLogUsers);
  }
  VI_CHECK_EQ(r.owner_action.empty(), !none);
  if (none) {
    VI_CHECK(r.owner_action.find("Performance Log Users") != std::string::npos);
    VI_CHECK(r.owner_action.find("S-1-5-32-559") != std::string::npos);
  }
  // An elevated token never carries Administrators as deny-only.
  if (r.elevated) VI_CHECK(!r.admin_deny_only);

  const auto again = vi::capture::probe_capture_privilege();
  VI_CHECK(again.level == r.level);
  VI_CHECK_EQ(again.elevated, r.elevated);
  VI_CHECK_EQ(again.perf_log_users_member, r.perf_log_users_member);
  VI_CHECK_EQ(again.admin_deny_only, r.admin_deny_only);
}

VI_TEST(privilege_level_names) {
  VI_CHECK_EQ(std::string(vi::capture::to_string(CapturePrivilege::Elevated)), std::string("elevated"));
  VI_CHECK_EQ(std::string(vi::capture::to_string(CapturePrivilege::PerfLogUsers)), std::string("perf_log_users"));
  VI_CHECK_EQ(std::string(vi::capture::to_string(CapturePrivilege::None)), std::string("none"));
}

VI_TEST(privilege_denied_realtime_start_maps_to_owner_action) {
  const auto r = vi::capture::probe_capture_privilege();
  if (r.level != CapturePrivilege::None) {
    std::printf("    (token may start real-time sessions: the refused-start mapping is not observable here)\n");
    return;
  }
  if (!vi::capture::presentmon_available()) {
    std::printf("    (built without the PresentMon subset: start() reports ERROR_NOT_SUPPORTED)\n");
    vi::capture::EtwPresentCapture cap;
    vi::capture::CaptureConfig cfg;
    cfg.target_pids = {1};
    cfg.stop_stale_on_conflict = false;
    const auto started = cap.start(cfg);
    VI_CHECK(!started.has_value());
    return;
  }
  // StartTraceW is refused for this token, so no ETW session is created; the destructor would stop it anyway.
  // stop_stale_on_conflict = false: a name conflict must never make this test stop someone else's session.
  vi::capture::EtwPresentCapture cap;
  vi::capture::CaptureConfig cfg;
  cfg.target_pids = {1};
  cfg.stop_stale_on_conflict = false;
  const auto started = cap.start(cfg);
  VI_REQUIRE(!started.has_value());
  const auto& e = started.error();
  std::printf("    start: code=%u message=%s\n", e.code, e.message.c_str());
  VI_CHECK_EQ(e.code, 5u);  // ERROR_ACCESS_DENIED (winerror.h)
  VI_CHECK_EQ(e.message, std::string("real-time ETW needs Performance Log Users or elevation"));
  VI_CHECK(!e.owner_action.empty());
  VI_CHECK(!cap.running());
}
