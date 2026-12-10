// Environment fingerprint (read-only, unelevated): the HAGS query yields a bool or a recorded NTSTATUS, the
// display refresh equals the EnumDisplaySettingsW mode, the OS build comes from RtlGetVersion, and the foreign-CPU
// sampler counts CPU time of other processes without opening excluded images.
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <string>

#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/core/timer.h"
#include "vi/telemetry/environment.h"
#include "vi/telemetry/telemetry.h"

using namespace vi::telemetry;

VI_TEST(environment_hags_is_bool_or_recorded_ntstatus) {
  std::string desc;
  const auto luid = default_adapter_luid(&desc);
  VI_REQUIRE(luid.has_value());
  std::printf("    adapter %s (%s)\n", desc.c_str(), to_string(*luid).c_str());
  const HagsState h = query_hags(*luid);
  if (h.enabled.has_value()) {
    VI_CHECK(h.ntstatus == 0);
    VI_CHECK(h.stage.empty());
    VI_CHECK(h.supported.has_value() && h.enabled_by_default.has_value());
    std::printf("    HAGS supported=%d enabled=%d enabled_by_default=%d\n", *h.supported, *h.enabled,
                *h.enabled_by_default);
  } else {
    VI_CHECK(h.ntstatus != 0);
    VI_CHECK(h.stage == "open" || h.stage == "query");
    std::printf("    HAGS query failed at %s: NTSTATUS 0x%08X\n", h.stage.c_str(), static_cast<unsigned>(h.ntstatus));
  }
  // A LUID that names no adapter must fail at "open" with a recorded status, never report a bool.
  const HagsState none = query_hags(Luid{0xFFFFFFF0u, 0x7FFFFFF0});
  VI_CHECK(!none.enabled.has_value());
  VI_CHECK(none.ntstatus != 0);
  VI_CHECK_EQ(none.stage, std::string("open"));
}

VI_TEST(environment_refresh_equals_enum_display_settings) {
  DEVMODEW dm{};
  dm.dmSize = sizeof dm;
  if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm)) VI_SKIP("no display attached to this session");
  const auto modes = query_display_modes();
  VI_REQUIRE(!modes.empty());
  const DisplayMode* primary = nullptr;
  for (const auto& m : modes) {
    std::printf("    %s%s %ux%u @ %u Hz\n", m.device.c_str(), m.primary ? " (primary)" : "", m.width, m.height,
                m.refresh_hz);
    if (m.primary) primary = &m;
  }
  VI_REQUIRE(primary != nullptr);
  VI_CHECK_EQ(primary->refresh_hz, static_cast<uint32_t>(dm.dmDisplayFrequency));
  VI_CHECK_EQ(primary->width, static_cast<uint32_t>(dm.dmPelsWidth));
  VI_CHECK_EQ(primary->height, static_cast<uint32_t>(dm.dmPelsHeight));
}

VI_TEST(environment_fingerprint_structure) {
  const auto luid = default_adapter_luid();
  VI_REQUIRE(luid.has_value());
  EnvironmentOptions opt;
  opt.defender_window_ms = 250;
  const auto f = query_environment(*luid, opt);
  VI_CHECK(f.adapter_luid == *luid);
  VI_CHECK(!f.adapter_description.empty());
  VI_CHECK(!f.umd_version.empty());
  VI_CHECK_EQ(f.os.source, std::string("RtlGetVersion"));
  VI_CHECK(f.os.major >= 10);
  VI_CHECK(f.os.build > 0);
  VI_CHECK(f.ac_online.has_value());
  VI_CHECK(!f.displays.empty());
  if (f.defender_cpu_s) {
    VI_CHECK(*f.defender_cpu_s >= 0);
    VI_CHECK(!f.defender_source.empty());
  } else {
    VI_CHECK(!f.defender_error.empty());
  }
  vi::json::DumpOptions o;
  o.indent = 0;
  o.round_trip_doubles = true;
  const std::string text = f.to_json().dump(o);
  std::printf("    %s\n", text.c_str());
  const auto parsed = vi::json::parse(text);
  VI_REQUIRE(parsed.has_value());
  for (const char* k : {"adapter_luid", "umd_version", "hags", "os", "power", "displays", "background_noise"})
    VI_CHECK(parsed->find(k) != nullptr);
  const auto* noise = parsed->find("background_noise");
  VI_REQUIRE(noise != nullptr);
  for (const char* k : {"wsl_vm_running_heuristic", "defender_cpu_s", "documents_on_onedrive_heuristic"})
    VI_CHECK(noise->find(k) != nullptr);
  // Only the OneDrive verdict is recorded, never the Documents path itself.
  VI_CHECK(text.find("Documents") == std::string::npos);
}

VI_TEST(environment_foreign_cpu_sampler_counts_other_processes) {
  // This process is NOT excluded, so CPU it burns between begin() and end() is foreign time.
  ForeignCpuSampler fs;
  fs.begin();
  vi::Stopwatch sw;
  volatile double sink = 0;
  while (sw.elapsed_ms() < 300) sink = sink + 1.0;
  const auto r = fs.end();
  std::printf("    foreign %.3f s, measured %u, denied %u, started %u, exited %u, excluded %u\n", r.foreign_cpu_s,
              r.measured, r.denied, r.started_during, r.exited_during, r.excluded);
  VI_CHECK(r.measured > 0);
  VI_CHECK(r.foreign_cpu_s > 0);
  VI_CHECK(r.excluded >= 1);  // at least the System Idle Process (pid 0)

  // Excluding this process by PID and by image prefix: both are counted as excluded, never opened.
  ForeignCpuSampler::Options o;
  o.exclude_pids = {GetCurrentProcessId()};
  o.exclude_image_prefixes = {"test_telemetry_environment"};
  ForeignCpuSampler ex(o);
  ex.begin();
  const auto r2 = ex.end();
  VI_CHECK(r2.excluded >= 2);
  VI_CHECK(r2.foreign_cpu_s >= 0);
  const auto j = r2.to_json();
  VI_CHECK(j.find("denied_unknown") != nullptr);
}
