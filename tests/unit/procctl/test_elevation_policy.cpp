// test_procctl_elevation_policy: an injected elevated-token probe makes both launch paths refuse (and a failing probe
// refuses too: fail closed). The URI path is exercised only through the ShellExecute test seam, so no real URI
// handler is ever started.
#include "procctl_test_support.h"  // <windows.h> first

#include <shellapi.h>  // SEE_MASK_* (shellapi.h:402-407)

#include <cstdio>

#include "vi/core/test.h"
#include "vi/procctl/launch.h"

using namespace vi::procctl;
using namespace vi::procctl::testing;

namespace {

ElevationProbe fake_probe(bool elevated) {
  return [elevated]() -> std::expected<bool, Error> { return elevated; };
}

struct HookLog {
  int calls = 0;
  ShellLaunchRequest last;
};

ShellExecuteHook recording_hook(HookLog& log) {
  return [&log](const ShellLaunchRequest& r) -> std::expected<void, Error> {
    ++log.calls;
    log.last = r;
    return {};
  };
}

}  // namespace

VI_TEST(elevation_elevated_probe_refuses_both_launches) {
  HookLog log;
  LaunchPolicy pol;
  pol.elevation_probe = fake_probe(true);
  pol.shell_execute = recording_hook(log);
  pol.create_no_window = true;

  auto direct = launch_direct(dummy_exe(), L"", bin_dir(), KnobRequest{}, pol);
  VI_REQUIRE(!direct.has_value());
  VI_CHECK(direct.error().code == Errc::refused);
  VI_CHECK(direct.error().message.find("elevated") != std::string::npos);

  auto uri = launch_uri(L"steam://rungameid/0", pol);
  VI_REQUIRE(!uri.has_value());
  VI_CHECK(uri.error().code == Errc::refused);
  VI_CHECK_EQ(log.calls, 0);  // ShellExecuteExW was never reached
}

VI_TEST(elevation_probe_failure_fails_closed) {
  HookLog log;
  LaunchPolicy pol;
  pol.elevation_probe = []() -> std::expected<bool, Error> {
    return std::unexpected(Error{Errc::win32, ERROR_ACCESS_DENIED, "probe failed"});
  };
  pol.shell_execute = recording_hook(log);
  auto direct = launch_direct(dummy_exe(), L"", bin_dir(), KnobRequest{}, pol);
  VI_CHECK(!direct.has_value() && direct.error().code == Errc::refused);
  auto uri = launch_uri(L"steam://rungameid/0", pol);
  VI_CHECK(!uri.has_value() && uri.error().code == Errc::refused);
  VI_CHECK_EQ(log.calls, 0);
}

VI_TEST(elevation_unelevated_probe_allows_launches) {
  HookLog log;
  LaunchPolicy pol;
  pol.elevation_probe = fake_probe(false);
  pol.shell_execute = recording_hook(log);
  pol.create_no_window = true;

  // URI path: SEE_MASK_NOASYNC set, SEE_MASK_NOCLOSEPROCESS never (no process handle for anti-cheat titles).
  auto uri = launch_uri(L"steam://rungameid/0", pol);
  VI_REQUIRE(uri.has_value());
  VI_CHECK_EQ(log.calls, 1);
  VI_CHECK((log.last.mask & SEE_MASK_NOASYNC) != 0);
  VI_CHECK((log.last.mask & SEE_MASK_NOCLOSEPROCESS) == 0);
  VI_CHECK(log.last.verb == L"open");
  VI_CHECK(log.last.uri == L"steam://rungameid/0");
  // Malformed URIs and file: URIs are refused before the shell is involved.
  for (const wchar_t* bad : {L"C:\\Windows\\notepad.exe", L"notepad.exe", L"file:///C:/Windows/notepad.exe", L":x",
                             L"1abc:foo"}) {
    auto r = launch_uri(bad, pol);
    VI_CHECK(!r.has_value() && r.error().code == Errc::invalid_request);
  }
  VI_CHECK_EQ(log.calls, 1);

  // Direct path: a test child starts and dies with its job. The fake probe says "not elevated", so this part runs only
  // when that is really true (nothing is ever launched from an elevated token).
  skip_if_elevated();
  auto direct = launch_direct(dummy_exe(), L"", bin_dir(), KnobRequest{}, pol);
  VI_REQUIRE(direct.has_value());
  HANDLE h = direct->process.get();
  direct->job.reset();
  VI_CHECK_EQ(WaitForSingleObject(h, 30000), static_cast<DWORD>(WAIT_OBJECT_0));
}

VI_TEST(elevation_real_probe_and_override_flag) {
  // The real probe answers on this machine; the default policy follows it (an elevated run is refused, so nothing is
  // launched from an elevated token).
  auto real = token_is_elevated();
  VI_REQUIRE(real.has_value());
  std::printf("this test process is %selevated\n", *real ? "" : "not ");
  LaunchPolicy def;
  def.create_no_window = true;
  auto d = launch_direct(dummy_exe(), L"", bin_dir(), KnobRequest{}, def);
  VI_CHECK_EQ(d.has_value(), !*real);
  if (!d) VI_CHECK(d.error().code == Errc::refused);
  if (d) d->job.reset();

  // allow_elevated_launch overrides an elevated probe (vi_tune never sets it; only a manual owner launch may). Shown
  // with a FAKE elevated probe, and only when this process is really unelevated.
  skip_if_elevated();
  LaunchPolicy pol;
  pol.elevation_probe = fake_probe(true);
  pol.allow_elevated_launch = true;
  pol.create_no_window = true;
  auto direct = launch_direct(dummy_exe(), L"", bin_dir(), KnobRequest{}, pol);
  VI_REQUIRE(direct.has_value());
  HANDLE h = direct->process.get();
  direct->job.reset();
  VI_CHECK_EQ(WaitForSingleObject(h, 30000), static_cast<DWORD>(WAIT_OBJECT_0));
}
