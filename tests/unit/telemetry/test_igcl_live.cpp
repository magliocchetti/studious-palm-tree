// Live IGCL (unelevated). Skips (77) ONLY when IGCL is compiled out or System32\ControlLib.dll is absent.
// Asserts: the Authenticode gate accepts the driver's ControlLib.dll and refuses an unsigned PE; ctlInit succeeds
// (open() is available); 3 samples have strictly increasing timeStamp and non-decreasing gpuEnergyCounter when
// those items are supported (bSupported is REPORTED, never assumed: driver 32.0.101.8860 exposes no GPU
// temperature and no power domains); the context is released by close() and can be re-created.
#include <windows.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>

#include "internal.h"  // private Authenticode helper (src/telemetry)
#include "vi/core/test.h"
#include "vi/core/win.h"
#include "vi/telemetry/sources.h"
#include "vi/telemetry/telemetry.h"

using namespace vi::telemetry;

namespace {

std::wstring system32_controllib() {
  wchar_t dir[MAX_PATH] = {};
  const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
  return (n && n < MAX_PATH) ? std::wstring(dir, n) + L"\\ControlLib.dll" : std::wstring();
}

void skip_unless_igcl() {
  if (!igcl::compiled_in()) VI_SKIP("IGCL compiled out (igcl_api.h absent at build time)");
  const auto p = system32_controllib();
  if (p.empty() || GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES)
    VI_SKIP("System32\\ControlLib.dll absent (no Intel graphics driver)");
}

size_t ch(const char* n) { return igcl::channel_index(n); }

}  // namespace

VI_TEST(igcl_authenticode_gate) {
  skip_unless_igcl();
  const auto ok = detail::verify_file_signature(system32_controllib());
  std::printf("    ControlLib.dll signature: valid=%d method=%s %s\n", ok.valid, ok.method.c_str(), ok.detail.c_str());
  VI_CHECK(ok.valid);
  // This test executable is an unsigned PE: the same gate must refuse it.
  wchar_t self[MAX_PATH] = {};
  const DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
  VI_REQUIRE(n > 0 && n < MAX_PATH);
  const auto bad = detail::verify_file_signature(self);
  std::printf("    unsigned test exe: valid=%d status=0x%08X %s\n", bad.valid, static_cast<unsigned>(bad.status),
              bad.detail.c_str());
  VI_CHECK(!bad.valid);
  // The same unsigned PE through a pinned handle (the IgclSource code path): still refused.
  vi::UniqueHandle self_pin(CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr));
  VI_REQUIRE(static_cast<bool>(self_pin));
  VI_CHECK(!detail::verify_file_signature(self, self_pin.get()).valid);
}

// The gate as IgclSource runs it: through a handle pinned with FILE_SHARE_READ only, for BOTH signature kinds. The
// embedded case is ControlLib.dll itself; the catalog fallback hashes the pinned handle after WinVerifyTrust already
// read through it, so inbox System32 binaries (catalog-signed by the OS) must verify identically with and without the
// pinned handle. Structure only: which inbox files are catalog-signed is reported, and at least one must be.
VI_TEST(igcl_authenticode_gate_through_pinned_handle) {
  skip_unless_igcl();
  wchar_t dir[MAX_PATH] = {};
  const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
  VI_REQUIRE(n > 0 && n < MAX_PATH);
  size_t catalog = 0;
  for (const wchar_t* name : {L"ControlLib.dll", L"notepad.exe", L"cmd.exe", L"where.exe", L"findstr.exe",
                              L"kernel32.dll"}) {
    const std::wstring path = std::wstring(dir, n) + L"\\" + name;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
    vi::UniqueHandle pin(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                     FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!pin) {
      std::printf("    %ls: cannot pin (error %lu), skipped\n", name, GetLastError());
      continue;
    }
    const auto by_path = detail::verify_file_signature(path);
    const auto pinned = detail::verify_file_signature(path, pin.get());
    std::printf("    %-16ls path: valid=%d %-8s pinned: valid=%d %-8s %s\n", name, by_path.valid, by_path.method.c_str(),
                pinned.valid, pinned.method.c_str(), pinned.detail.c_str());
    VI_CHECK(by_path.valid);
    VI_CHECK(pinned.valid);
    VI_CHECK_EQ(pinned.method, by_path.method);
    catalog += pinned.valid && pinned.method == "catalog";
  }
  VI_CHECK(catalog > 0);
}

VI_TEST(igcl_live_init_and_monotonic_telemetry) {
  skip_unless_igcl();
  auto src = make_igcl_source(default_adapter_luid());
  const SourceInfo info = src->open();
  if (!info.available) std::printf("    unavailable: %s\n", info.reason.c_str());
  VI_REQUIRE(info.available);  // ctlInit + device + first ctlPowerTelemetryGet succeeded
  std::printf("    %s\n", info.version.c_str());
  VI_CHECK_EQ(info.channels.size(), igcl::kChannelCount);
  // Report (never assert) what this driver supports.
  if (const auto* sup = info.meta.find("supported_items")) {
    if (const auto* obj = sup->as_object())
      for (const auto& [name, v] : *obj) {
        const auto* s = v.find("supported");
        const auto* u = v.find("units");
        const auto* acc = v.find("accepted");  // present for the sampled items only
        std::printf("    bSupported %-30s %-3s units=%s%s\n", name.c_str(),
                    (s && s->as_bool().value_or(false)) ? "yes" : "no", u ? u->dump(0).c_str() : "?",
                    acc ? (acc->as_bool().value_or(false) ? " accepted" : " REJECTED (type/unit)") : "");
      }
  }
  // Consistency, not support: a sampled channel carries a value only if open() accepted its item (bSupported,
  // double, expected unit), checked below on the first sample.
  const auto accepted = [&](const char* item) {
    const auto* sup = info.meta.find("supported_items");
    const auto* it = sup ? sup->find(item) : nullptr;
    const auto* acc = it ? it->find("accepted") : nullptr;
    return acc && acc->as_bool().value_or(false);
  };
  if (const auto* t = info.meta.find("temperature_sensors"))
    std::printf("    temperature sensors: %s\n", t->dump(0).c_str());
  if (const auto* p = info.meta.find("power_domains")) std::printf("    power domains: %s\n", p->dump(0).c_str());

  std::vector<RawSample> s(3);
  for (size_t i = 0; i < s.size(); ++i) {
    // Spaced beyond the header's documented 50 ms refresh contract (not a timing assertion).
    if (i) std::this_thread::sleep_for(std::chrono::milliseconds(120));
    VI_REQUIRE(src->sample(s[i]));
    VI_REQUIRE(s[i].values.size() == igcl::kChannelCount);
  }
  const auto ts = ch("timestamp_s"), en = ch("gpu_energy_j");
  const bool ts_supported = std::isfinite(s[0].values[ts]);
  const bool en_supported = std::isfinite(s[0].values[en]);
  std::printf("    timeStamp %s, gpuEnergyCounter %s\n", ts_supported ? "supported" : "unsupported",
              en_supported ? "supported" : "unsupported");
  for (const auto& [item, channel] : {std::pair{"timeStamp", "timestamp_s"}, std::pair{"gpuEnergyCounter", "gpu_energy_j"},
                                      std::pair{"gpuCurrentClockFrequency", "gpu_clock_mhz"},
                                      std::pair{"globalActivityCounter", "global_activity_s"},
                                      std::pair{"renderComputeActivityCounter", "render_compute_activity_s"},
                                      std::pair{"mediaActivityCounter", "media_activity_s"}}) {
    // Code-certain direction only: an item open() did not accept never yields a value.
    if (!accepted(item) && !std::isnan(s[0].values[ch(channel)]))
      vi::test::report_failure(__FILE__, __LINE__, std::string(channel) + " has a value although its item was rejected");
  }
  for (size_t i = 1; i < s.size(); ++i) {
    VI_CHECK(s[i].qpc > s[i - 1].qpc);
    if (ts_supported) VI_CHECK(s[i].values[ts] > s[i - 1].values[ts]);
    if (en_supported) VI_CHECK(s[i].values[en] >= s[i - 1].values[en]);
    // Activity counters are monotonic busy-seconds when supported.
    for (const char* a : {"global_activity_s", "render_compute_activity_s", "media_activity_s"}) {
      const double x0 = s[i - 1].values[ch(a)], x1 = s[i].values[ch(a)];
      if (std::isfinite(x0) && std::isfinite(x1)) VI_CHECK(x1 >= x0);
    }
  }
  // Flags are recorded as 1 (true) or 0 (false_or_unsupported), never NaN after a successful call.
  for (const auto& [f, kind] : {std::pair{"gpu_power_limited", igcl::LimitKind::Power},
                                std::pair{"gpu_temperature_limited", igcl::LimitKind::Temperature},
                                std::pair{"gpu_current_limited", igcl::LimitKind::Current},
                                std::pair{"gpu_voltage_limited", igcl::LimitKind::Voltage},
                                std::pair{"gpu_utilization_limited", igcl::LimitKind::Utilization}}) {
    const double v = s.back().values[ch(f)];
    VI_CHECK(v == 0.0 || v == 1.0);
    igcl::FreqState fs;
    fs.request_mhz = s.back().values[ch("gpu_freq_request_mhz")];
    fs.tdp_mhz = s.back().values[ch("gpu_freq_tdp_mhz")];
    fs.actual_mhz = s.back().values[ch("gpu_freq_actual_mhz")];
    fs.throttle_reasons = s.back().values[ch("gpu_freq_throttle_reasons")];
    std::printf("    %-24s raw=%g throttleReasons=%g verdict=%s\n", f, v, fs.throttle_reasons,
                igcl::to_string(igcl::limit_verdict(kind, v, fs)));
  }
  src->close();
  // close() released the IGCL context and the library: a fresh source initialises again.
  auto again = make_igcl_source(std::nullopt);
  VI_CHECK(again->open().available);
  // A second source while the first is open: the verification pin (read-only share mode) must coexist with the
  // already-mapped ControlLib.dll image, and each source owns its own ctlInit context.
  auto second = make_igcl_source(std::nullopt);
  const SourceInfo second_info = second->open();
  if (!second_info.available) std::printf("    second source unavailable: %s\n", second_info.reason.c_str());
  VI_CHECK(second_info.available);
  RawSample a, b;
  VI_CHECK(again->sample(a));
  VI_CHECK(second->sample(b));
  second->close();
  VI_CHECK(again->sample(a));  // closing one context leaves the other working
  again->close();
}

VI_TEST(igcl_live_sampler_thread) {
  skip_unless_igcl();
  SamplerConfig cfg;
  cfg.emi = cfg.pdh = cfg.battery = cfg.power_mode = false;
  Sampler sampler(cfg);
  const auto infos = sampler.start();
  VI_REQUIRE(infos.size() == 5);
  VI_CHECK(infos[1].kind == SourceKind::Igcl);
  VI_REQUIRE(infos[1].available);
  // Liveness, not timing: wait (up to a generous bound) until the thread has produced a few samples.
  size_t n = 0;
  for (int i = 0; i < 200 && n < 3; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    n = 0;
    for (const auto& x : sampler.snapshot().samples) n += x.kind == SourceKind::Igcl;
  }
  sampler.stop();
  VI_CHECK(!sampler.running());
  std::printf("    %zu IGCL samples\n", n);
  VI_CHECK(n >= 3);
}
