// Live EMI (unelevated): skips (77) ONLY when the machine has no energy-meter device. Checks physically certain
// properties only: the four RAPL channels are found by name, every energy counter is non-decreasing and every
// device clock strictly increasing across samples. No power value is asserted.
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <thread>

#include "vi/core/test.h"
#include "vi/core/win.h"
#include "vi/runtime/topology.h"
#include "vi/telemetry/sources.h"
#include "vi/telemetry/telemetry.h"

using namespace vi::telemetry;

namespace {

// Threads of THIS process whose description (SetThreadDescription, set by the sampler's thread policy) starts with
// `prefix`: proves that stop() left no sampler thread behind.
size_t threads_named(std::wstring_view prefix) {
  size_t n = 0;
  vi::UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
  if (!snap) return n;
  THREADENTRY32 te{};
  te.dwSize = sizeof te;
  for (BOOL ok = Thread32First(snap.get(), &te); ok; ok = Thread32Next(snap.get(), &te)) {
    if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
    vi::UniqueHandle h(OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID));
    if (!h) continue;
    PWSTR desc = nullptr;
    if (SUCCEEDED(GetThreadDescription(h.get(), &desc)) && desc) {
      if (std::wstring_view(desc).starts_with(prefix)) ++n;
      LocalFree(desc);
    }
  }
  return n;
}

void skip_if_no_device(const SourceInfo& info) {
  if (!info.available && info.reason.rfind("no EMI device", 0) == 0) VI_SKIP(info.reason);
}

bool has_channel(const SourceInfo& info, const std::string& name) {
  for (const auto& c : info.channels)
    if (c == name) return true;
  return false;
}

}  // namespace

VI_TEST(emi_live_rapl_channels_and_monotonic_counters) {
  auto src = make_emi_source();
  const SourceInfo info = src->open();
  skip_if_no_device(info);
  if (!info.available) std::printf("    unavailable: %s\n", info.reason.c_str());
  VI_REQUIRE(info.available);
  std::printf("    %s\n", info.version.c_str());
  for (const char* n : {emi::kRaplPkg, emi::kRaplPp0, emi::kRaplPp1, emi::kRaplDram}) {
    VI_CHECK(has_channel(info, std::string(n) + emi::kEnergySuffix));
    VI_CHECK(has_channel(info, std::string(n) + emi::kTimeSuffix));
  }
  VI_REQUIRE(info.channels.size() % 2 == 0);
  std::vector<RawSample> samples;
  for (int i = 0; i < 5; ++i) {
    if (i) std::this_thread::sleep_for(std::chrono::milliseconds(25));  // > the ~1.2 ms counter granularity
    RawSample s;
    VI_REQUIRE(src->sample(s));
    VI_REQUIRE(s.values.size() == info.channels.size());
    samples.push_back(std::move(s));
  }
  src->close();
  VI_REQUIRE(samples.size() >= 2);
  for (size_t i = 1; i < samples.size(); ++i) {
    VI_CHECK(samples[i].qpc > samples[i - 1].qpc);
    VI_CHECK(samples[i].source_time_s > samples[i - 1].source_time_s);
    for (size_t c = 0; c < info.channels.size(); c += 2) {
      const double e0 = samples[i - 1].values[c], e1 = samples[i].values[c];
      const double t0 = samples[i - 1].values[c + 1], t1 = samples[i].values[c + 1];
      VI_CHECK(std::isfinite(e0) && std::isfinite(e1));
      if (!(e1 >= e0)) vi::test::report_failure(__FILE__, __LINE__, info.channels[c] + " decreased");
      if (!(t1 > t0)) vi::test::report_failure(__FILE__, __LINE__, info.channels[c + 1] + " did not increase");
    }
  }
  // The first stored energy is relative to the session base: exactly 0 at open() is not guaranteed (open measured
  // once before), but it can never be negative without a counter reset.
  VI_CHECK(samples.front().values[0] >= 0);
}

VI_TEST(emi_live_sampler_thread_and_summary) {
  SamplerConfig cfg;
  cfg.igcl = cfg.pdh = cfg.battery = cfg.power_mode = false;
  Sampler sampler(cfg);
  const auto infos = sampler.start();
  VI_REQUIRE(infos.size() == 5);
  VI_CHECK(infos[0].kind == SourceKind::Emi);
  skip_if_no_device(infos[0]);
  VI_REQUIRE(infos[0].available);
  for (size_t i = 1; i < infos.size(); ++i) VI_CHECK(!infos[i].available);
  // Liveness, not timing: wait (up to a generous bound) until the thread has produced a few samples.
  for (int i = 0; i < 200 && sampler.snapshot().samples.size() < 5; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  sampler.stop();
  VI_CHECK(!sampler.running());
  const auto log = sampler.snapshot();
  size_t n = 0;
  int64_t first = 0, last = 0;
  for (const auto& s : log.samples) {
    VI_CHECK(s.kind == SourceKind::Emi);
    if (n == 0) first = s.qpc;
    last = s.qpc;
    ++n;
  }
  std::printf("    %zu EMI samples\n", n);
  VI_REQUIRE(n >= 2);
  const auto sum = summarize(log, first, last, vi::runtime::system_topology());
  for (const auto& r : sum.invalid_reasons) std::printf("    invalid: %s\n", r.c_str());
  VI_CHECK(sum.valid);
  VI_CHECK(std::isfinite(sum.pkg.energy_j) && sum.pkg.energy_j >= 0);
  VI_CHECK(std::isfinite(sum.pp0.energy_j) && sum.pp0.energy_j >= 0);
  // The thread was placed on the efficiency class with EcoQoS (structure only).
  const auto* thread = infos[0].meta.find("thread");
  VI_REQUIRE(thread != nullptr);
  VI_CHECK(thread->find("qos") != nullptr);
  // A stopped sampler can start again (every handle was released).
  Sampler again(cfg);
  VI_CHECK(again.start()[0].available);
  again.stop();
}

// Every source at once, as vi_tune runs it: each available periodic source produces samples whose width matches its
// channel list, power notifications deliver their initial (baseline) values, stop() joins every sampler thread, and
// the start() result is detached from the log (stop() annotates the log's copy only).
VI_TEST(sampler_all_sources_start_and_stop_cleanly) {
  SamplerConfig cfg;  // every source on, default rates
  cfg.target_pid = GetCurrentProcessId();
  Sampler sampler(cfg);
  const auto infos = sampler.start();
  VI_REQUIRE(infos.size() == std::size(kAllSourceKinds));
  for (size_t i = 0; i < infos.size(); ++i) {
    VI_CHECK(infos[i].kind == kAllSourceKinds[i]);
    std::printf("    %-10s %s %s\n", to_string(infos[i].kind), infos[i].available ? "available" : "unavailable:",
                infos[i].reason.c_str());
  }
  skip_if_no_device(infos[0]);
  // Verified unelevated on this machine (design): EMI, PDH, battery and the power notifications. IGCL is covered by
  // test_telemetry_igcl_live and is only reported here.
  VI_CHECK(infos[0].available);
  VI_CHECK(infos[2].available);
  VI_CHECK(infos[3].available);
  VI_CHECK(infos[4].available);
  std::map<SourceKind, size_t> want;
  for (const auto& i : infos)
    if (i.available && i.kind != SourceKind::PowerMode) want[i.kind] = 2;
  VI_CHECK(threads_named(L"vi.telemetry.") >= want.size());  // one live thread per available periodic source

  // Liveness, not timing: wait (up to a generous bound; the battery source runs at 1 Hz) for 2 samples per source
  // and for the initial effective-power-mode value, which the OS delivers right after registration.
  const auto ready = [&](const TelemetryLog& log) {
    std::map<SourceKind, size_t> got;
    for (const auto& s : log.samples) ++got[s.kind];
    for (const auto& [k, n] : want)
      if (got[k] < n) return false;
    return std::any_of(log.power_events.begin(), log.power_events.end(),
                       [](const PowerEvent& e) { return e.kind == PowerEventKind::EffectiveMode && e.initial; });
  };
  for (int i = 0; i < 300 && !ready(sampler.snapshot()); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  sampler.stop();
  VI_CHECK(!sampler.running());
  VI_CHECK_EQ(threads_named(L"vi.telemetry."), size_t{0});

  const TelemetryLog log = sampler.snapshot();
  VI_CHECK(ready(log));
  std::map<SourceKind, int64_t> last_qpc;
  std::map<SourceKind, size_t> count;
  for (const auto& s : log.samples) {
    const SourceInfo* src = log.source(s.kind);
    VI_REQUIRE(src != nullptr && src->available);
    VI_CHECK_EQ(s.values.size(), src->channels.size());
    if (last_qpc.count(s.kind)) VI_CHECK(s.qpc > last_qpc[s.kind]);  // acquisition order per source
    last_qpc[s.kind] = s.qpc;
    ++count[s.kind];
  }
  for (const auto& [k, n] : count) std::printf("    %zu %s samples\n", n, to_string(k));
  for (const auto& e : log.power_events) std::printf("    power event: %s\n", e.description.c_str());
  // stop() annotated the log's own copy of each periodic source; the caller's start() result is untouched.
  VI_CHECK(log.source(SourceKind::Emi)->meta.find("sample_failures") != nullptr);
  VI_CHECK(infos[0].meta.find("sample_failures") == nullptr);

  // Summary over the span every energy source covers.
  int64_t b = INT64_MIN, e = INT64_MAX;
  for (SourceKind k : {SourceKind::Emi, SourceKind::Igcl}) {
    if (!want.count(k)) continue;
    int64_t first = INT64_MAX, last = INT64_MIN;
    for (const auto& s : log.samples)
      if (s.kind == k) first = std::min(first, s.qpc), last = std::max(last, s.qpc);
    b = std::max(b, first);
    e = std::min(e, last);
  }
  VI_REQUIRE(b < e);
  const auto sum = summarize(log, b, e, vi::runtime::system_topology());
  for (const auto& r : sum.invalid_reasons) std::printf("    invalid: %s\n", r.c_str());
  // Only a real power-mode / AC change during the run may invalidate the window (reported above).
  if (sum.power_mode_changes == 0) VI_CHECK(sum.valid);
  VI_CHECK(std::isfinite(sum.pkg.energy_j) && sum.pkg.energy_j >= 0);
  VI_CHECK(sum.ac_online.has_value());
}
