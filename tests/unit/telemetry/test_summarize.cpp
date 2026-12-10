// summarize() on synthetic logs: exact energy integration with linear edge interpolation (relative error
// <= 1e-12), source-clock rates, IGCL busy/clock statistics, PDH per-class CPU MHz, battery W on DC, and window
// invalidation by power events, counter resets and missing coverage.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "vi/core/test.h"
#include "vi/runtime/topology.h"
#include "vi/telemetry/sources.h"
#include "vi/telemetry/telemetry.h"

using namespace vi::telemetry;

namespace {

constexpr int64_t kFreq = 10'000'000;          // 10 MHz QPC (100 ns ticks)
constexpr int64_t kQ0 = 7'000'000'000'000;     // a realistic absolute QPC (~8 days of uptime)
constexpr int64_t kStep = 100'000;             // 10 ms between EMI samples
constexpr int kSamples = 201;                  // t = 0 .. 2 s

bool rel_eq(double got, double want, double tol = 1e-12) {
  if (!std::isfinite(got)) return false;
  const double scale = std::max(std::fabs(want), 1e-300);
  return std::fabs(got - want) / scale <= tol;
}

#define CHECK_REL(got, want)                                                                                   \
  do {                                                                                                         \
    const double g_ = (got), w_ = (want);                                                                      \
    if (!rel_eq(g_, w_))                                                                                       \
      ::vi::test::report_failure(__FILE__, __LINE__,                                                            \
                                 std::string(#got) + " = " + std::to_string(g_) + ", want " + std::to_string(w_)); \
  } while (0)

double t_of(int64_t q) { return static_cast<double>(q - kQ0) / static_cast<double>(kFreq); }

// Energies (J) as functions of t (s).
double e_pkg(double t) { return 15.0 * t; }                              // constant 15 W
double e_pp0(double t) { return t < 1.0 ? 5.0 * t : 5.0 + 9.0 * (t - 1.0); }  // 5 W then 9 W, knee on a sample
double e_pp1(double t) { return 0.05 * t; }
double e_dram(double t) { return 0.4 * t; }

SourceInfo emi_info() {
  SourceInfo s;
  s.kind = SourceKind::Emi;
  s.available = true;
  s.hz = 100;
  for (const char* n : {emi::kRaplPkg, emi::kRaplPp0, emi::kRaplPp1, emi::kRaplDram}) {
    s.channels.push_back(std::string(n) + emi::kEnergySuffix);
    s.channels.push_back(std::string(n) + emi::kTimeSuffix);
  }
  return s;
}

void add_emi(TelemetryLog& log) {
  log.sources.push_back(emi_info());
  for (int i = 0; i < kSamples; ++i) {
    RawSample s;
    s.kind = SourceKind::Emi;
    s.qpc = kQ0 + i * kStep;
    const double t = t_of(s.qpc);
    const double time_100ns = static_cast<double>(s.qpc - kQ0) + 5e10;  // device clock with its own offset
    s.source_time_s = time_100ns * 1e-7;
    for (double e : {e_pkg(t), e_pp0(t), e_pp1(t), e_dram(t)}) {
      s.values.push_back(e / emi::kJoulesPerPwh);  // pWh
      s.values.push_back(time_100ns);
    }
    log.samples.push_back(std::move(s));
  }
}

SourceInfo igcl_info() {
  SourceInfo s;
  s.kind = SourceKind::Igcl;
  s.available = true;
  s.hz = 20;
  for (const char* c : igcl::kChannels) s.channels.push_back(c);
  return s;
}

size_t ich(const char* n) { return igcl::channel_index(n); }

// IGCL every 50 ms: 2 W, 40% global / 25% render / 0% media busy, clocks alternating 400 / 800 MHz.
void add_igcl(TelemetryLog& log, int power_limited_every = 0) {
  log.sources.push_back(igcl_info());
  for (int i = 0; i * 5 * kStep <= (kSamples - 1) * kStep; ++i) {
    RawSample s;
    s.kind = SourceKind::Igcl;
    s.qpc = kQ0 + i * 5 * kStep;
    const double t = t_of(s.qpc);
    s.values.assign(igcl::kChannelCount, kNaN);
    s.values[ich("timestamp_s")] = 100.0 + t;
    s.values[ich("gpu_energy_j")] = 2.0 * t;
    s.values[ich("global_activity_s")] = 0.4 * t;
    s.values[ich("render_compute_activity_s")] = 0.25 * t;
    s.values[ich("media_activity_s")] = 0.0;
    s.values[ich("gpu_clock_mhz")] = (i % 2) ? 800.0 : 400.0;
    s.values[ich("gpu_freq_request_mhz")] = 800.0;
    s.values[ich("gpu_freq_tdp_mhz")] = 1950.0;
    s.values[ich("gpu_freq_actual_mhz")] = s.values[ich("gpu_clock_mhz")];
    s.values[ich("gpu_freq_throttle_reasons")] = 0.0;
    const bool limited = power_limited_every && i % power_limited_every == 0;
    s.values[ich("gpu_power_limited")] = limited ? 1.0 : 0.0;
    if (limited) s.values[ich("gpu_freq_throttle_reasons")] = static_cast<double>(igcl::kThrottleAvgPowerCap);
    for (const char* f : {"gpu_temperature_limited", "gpu_current_limited", "gpu_voltage_limited",
                          "gpu_utilization_limited"})
      s.values[ich(f)] = 0.0;
    s.source_time_s = s.values[ich("timestamp_s")];
    log.samples.push_back(std::move(s));
  }
}

TelemetryLog base_log() {
  TelemetryLog log;
  log.qpc_freq = kFreq;
  add_emi(log);
  return log;
}

// Two classes: LP 0,0..0,1 performance (class 1), 0,2..0,3 efficiency (class 0).
vi::runtime::Topology synthetic_topology() {
  vi::runtime::Topology t;
  for (uint8_t i = 0; i < 4; ++i) {
    vi::runtime::CpuSet cs;
    cs.id = 256u + i;
    cs.group = 0;
    cs.logical_processor_index = i;
    cs.efficiency_class = i < 2 ? 1 : 0;
    t.cpu_sets.push_back(cs);
  }
  vi::runtime::CoreClass p, e;
  p.efficiency_class = 1;
  p.name = "performance";
  e.efficiency_class = 0;
  e.name = "efficiency";
  t.classes = {p, e};
  return t;
}

}  // namespace

VI_TEST(summarize_exact_energy_with_edge_interpolation) {
  const auto log = base_log();
  const auto topo = synthetic_topology();
  // Window edges strictly between samples.
  const int64_t b = kQ0 + 123'457, e = kQ0 + 15'432'101;
  const auto s = summarize(log, b, e, topo);
  VI_CHECK(s.valid);
  for (const auto& r : s.invalid_reasons) std::printf("    invalid: %s\n", r.c_str());
  const double tb = t_of(b), te = t_of(e);
  CHECK_REL(s.seconds, te - tb);
  CHECK_REL(s.pkg.energy_j, e_pkg(te) - e_pkg(tb));
  CHECK_REL(s.pkg.avg_w, 15.0);
  CHECK_REL(s.pkg.p95_w, 15.0);
  CHECK_REL(s.pp0.energy_j, e_pp0(te) - e_pp0(tb));
  CHECK_REL(s.pp0.avg_w, (e_pp0(te) - e_pp0(tb)) / (te - tb));
  CHECK_REL(s.pp0.p95_w, 9.0);  // ~99 intervals at 5 W, ~55 at 9 W overlap the window
  CHECK_REL(s.pp1.energy_j, e_pp1(te) - e_pp1(tb));
  CHECK_REL(s.dram.energy_j, e_dram(te) - e_dram(tb));
  CHECK_REL(joules_per_frame(s, 90), (e_pkg(te) - e_pkg(tb)) / 90.0);
  VI_CHECK(std::isnan(joules_per_frame(s, 0)));
  // No IGCL in this log: its GPU fields stay unknown, but a GPU energy figure (RAPL PP1) is reported, so the
  // not-yet-cross-validated caveat is still attached (design: in every report until the campaign validates it).
  VI_CHECK(std::isnan(s.igcl_gpu.energy_j));
  VI_REQUIRE(s.notes.size() == 1);
  VI_CHECK(s.notes[0].rfind("gpu_energy_sources_disagree", 0) == 0);
  VI_CHECK(s.notes[0].find("IGCL gpuEnergyCounter n/a") != std::string::npos);
}

VI_TEST(summarize_edges_on_samples_and_inside_one_interval) {
  const auto log = base_log();
  const auto topo = synthetic_topology();
  // Exactly on samples (the knee of PP0 at t = 1 s included).
  const auto s1 = summarize(log, kQ0 + 50 * kStep, kQ0 + 150 * kStep, topo);
  VI_CHECK(s1.valid);
  CHECK_REL(s1.pp0.energy_j, 5.0 * 0.5 + 9.0 * 0.5);
  CHECK_REL(s1.pkg.energy_j, 15.0);
  // Both edges inside the same 10 ms interval [t=1.20, 1.21]: E = P * dt.
  const int64_t b = kQ0 + 120 * kStep + 12'345, e = kQ0 + 120 * kStep + 87'654;
  const auto s2 = summarize(log, b, e, topo);
  VI_CHECK(s2.valid);
  CHECK_REL(s2.pp0.energy_j, 9.0 * (t_of(e) - t_of(b)));
  CHECK_REL(s2.pp0.p95_w, 9.0);
  // Adjacent windows add up exactly to the enclosing window (no energy lost or double counted at the seam).
  const int64_t m = kQ0 + 77 * kStep + 31'337;
  const auto a = summarize(log, kQ0 + 3, m, topo), c = summarize(log, m, kQ0 + 199 * kStep + 9, topo);
  const auto whole = summarize(log, kQ0 + 3, kQ0 + 199 * kStep + 9, topo);
  CHECK_REL(a.pp0.energy_j + c.pp0.energy_j, whole.pp0.energy_j);
}

VI_TEST(summarize_igcl_busy_clock_and_disagreement_note) {
  auto log = base_log();
  add_igcl(log);
  const auto s = summarize(log, kQ0 + 12'345, kQ0 + 17'654'321, synthetic_topology());
  VI_CHECK(s.valid);
  for (const auto& r : s.invalid_reasons) std::printf("    invalid: %s\n", r.c_str());
  CHECK_REL(s.igcl_gpu.avg_w, 2.0);
  CHECK_REL(s.igcl_gpu.energy_j, 2.0 * (t_of(kQ0 + 17'654'321) - t_of(kQ0 + 12'345)));
  // Busy fractions use the source clock (timestamp_s carries a 100 s offset: tolerance follows its ulp).
  VI_CHECK(std::fabs(s.gpu_busy_pct - 40.0) < 1e-9);
  VI_CHECK(std::fabs(s.render_busy_pct - 25.0) < 1e-9);
  VI_CHECK(std::fabs(s.media_busy_pct - 0.0) < 1e-9);
  VI_CHECK(s.gpu_clock.samples > 0);
  VI_CHECK(s.gpu_clock.p5_mhz == 400.0);
  VI_CHECK(s.gpu_clock.p95_mhz == 800.0);
  VI_CHECK(s.gpu_clock.avg_mhz > 400.0 && s.gpu_clock.avg_mhz < 800.0);
  CHECK_REL(s.gpu_request_mhz_avg, 800.0);
  CHECK_REL(s.gpu_tdp_mhz_avg, 1950.0);
  VI_CHECK_EQ(s.tdp_below_request_frac, 0.0);
  VI_CHECK_EQ(s.power_limited_frac, 0.0);
  bool note = false;
  for (const auto& n : s.notes) note = note || n.rfind("gpu_energy_sources_disagree", 0) == 0;
  VI_CHECK(note);
}

VI_TEST(summarize_power_event_invalidates_window) {
  auto log = base_log();
  PowerEvent init;
  init.qpc = kQ0 + 10 * kStep;
  init.kind = PowerEventKind::EffectiveMode;
  init.new_value = 2;
  init.initial = true;
  init.description = "initial balanced";
  log.power_events.push_back(init);
  // An initial (baseline) event is not a change.
  const auto ok = summarize(log, kQ0 + 5 * kStep, kQ0 + 20 * kStep, synthetic_topology());
  VI_CHECK(ok.valid);
  VI_CHECK_EQ(ok.power_mode_changes, 0u);

  PowerEvent ch;
  ch.qpc = kQ0 + 100 * kStep;
  ch.kind = PowerEventKind::EffectiveMode;
  ch.old_value = 2;
  ch.new_value = 4;
  ch.description = "balanced -> max_performance";
  log.power_events.push_back(ch);
  const auto bad = summarize(log, kQ0 + 50 * kStep, kQ0 + 150 * kStep, synthetic_topology());
  VI_CHECK(!bad.valid);
  VI_CHECK_EQ(bad.power_mode_changes, 1u);
  VI_REQUIRE(!bad.invalid_reasons.empty());
  VI_CHECK(bad.invalid_reasons[0].find("balanced -> max_performance") != std::string::npos);
  // Energy is still reported for diagnosis.
  CHECK_REL(bad.pkg.energy_j, 15.0);
  // A window that ends before the event stays valid.
  VI_CHECK(summarize(log, kQ0 + 50 * kStep, kQ0 + 100 * kStep, synthetic_topology()).valid);
}

VI_TEST(summarize_rejects_uncovered_reset_and_empty_windows) {
  const auto topo = synthetic_topology();
  auto log = base_log();
  const auto before = summarize(log, kQ0 - 1, kQ0 + 50 * kStep, topo);
  VI_CHECK(!before.valid);
  VI_CHECK(std::isnan(before.pkg.energy_j));
  const auto after = summarize(log, kQ0, kQ0 + kSamples * kStep, topo);
  VI_CHECK(!after.valid);
  VI_CHECK(!summarize(log, kQ0 + 10, kQ0 + 10, topo).valid);
  VI_CHECK(!summarize(log, kQ0 + 10, kQ0 + 5, topo).valid);
  // Counter reset (a decrease) inside the window.
  log.samples[60].values[0] = 0.0;  // PKG energy drops
  const auto reset = summarize(log, kQ0 + 50 * kStep, kQ0 + 70 * kStep, topo);
  VI_CHECK(!reset.valid);
  bool mentions = false;
  for (const auto& r : reset.invalid_reasons) mentions = mentions || r.find("decreased") != std::string::npos;
  VI_CHECK(mentions);
  // Outside the reset the window is fine.
  VI_CHECK(summarize(log, kQ0 + 100 * kStep, kQ0 + 120 * kStep, topo).valid);
}

VI_TEST(summarize_pdh_cpu_classes_and_target) {
  TelemetryLog log;
  log.qpc_freq = kFreq;
  SourceInfo p;
  p.kind = SourceKind::Pdh;
  p.available = true;
  p.hz = 10;
  for (int lp = 0; lp < 4; ++lp)
    for (const char* f : pdh::kCpuFields) p.channels.push_back("cpu.0," + std::to_string(lp) + "." + f);
  for (const char* c : {pdh::kGpuBusiestPct, pdh::kGpu3dPct, pdh::kTargetPid, pdh::kTargetBusiestPct, pdh::kTarget3dPct,
                        pdh::kTargetSharedBytes, pdh::kTargetLocalBytes, pdh::kAdapterSharedBytes,
                        pdh::kThermalMinPassiveLimitPct, pdh::kThermalThrottleReasons, pdh::kThermalZones})
    p.channels.push_back(c);
  log.sources.push_back(p);
  for (int i = 0; i < 10; ++i) {
    RawSample s;
    s.kind = SourceKind::Pdh;
    s.qpc = kQ0 + i * 1'000'000;
    s.values.assign(p.channels.size(), kNaN);
    for (int lp = 0; lp < 4; ++lp) {
      const size_t at = static_cast<size_t>(lp) * 6;
      s.values[at + 0] = 2200.0;                      // Processor Frequency
      s.values[at + 1] = lp < 2 ? 150.0 : 100.0;      // % Processor Performance (turbo above 100)
      s.values[at + 3] = i == 5 && lp == 3 ? 80.0 : 100.0;  // % Performance Limit
    }
    const size_t g = 24;
    s.values[g + 0] = 30.0;
    s.values[g + 4] = 20.0 + i;                       // target 3D
    s.values[g + 5] = 1000.0 * (i + 1);               // target shared bytes
    s.values[g + 8] = i == 7 ? 90.0 : 100.0;          // thermal passive limit
    log.samples.push_back(std::move(s));
  }
  const auto s = summarize(log, kQ0, kQ0 + 10'000'000, synthetic_topology());
  VI_CHECK(s.valid);
  VI_REQUIRE(s.cpu_effective_mhz.count("performance") == 1);
  VI_REQUIRE(s.cpu_effective_mhz.count("efficiency") == 1);
  CHECK_REL(s.cpu_effective_mhz.at("performance"), 3300.0);
  CHECK_REL(s.cpu_effective_mhz.at("efficiency"), 2200.0);
  VI_CHECK_EQ(s.min_perf_limit_pct, 80.0);
  VI_CHECK_EQ(s.min_passive_limit_pct, 90.0);
  CHECK_REL(s.gpu_util_pct, 30.0);
  CHECK_REL(s.target_3d_util_pct, 24.5);
  CHECK_REL(s.target_shared_bytes_avg, 5500.0);
  VI_CHECK_EQ(s.target_shared_bytes_max, 10000.0);
  // No GPU energy figure in this log, so no GPU-energy caveat; PDH had samples in the window, so no PDH note.
  VI_CHECK(s.notes.empty());

  // No adapter LUID resolved: every GPU gauge is NaN, yet the window does hold PDH samples (CPU fields), so there is
  // still no "no sample" note; a window between two samples does get it.
  for (auto& x : log.samples) x.values[24 + 0] = kNaN;
  const auto no_gpu = summarize(log, kQ0, kQ0 + 10'000'000, synthetic_topology());
  VI_CHECK(std::isnan(no_gpu.gpu_util_pct));
  CHECK_REL(no_gpu.cpu_effective_mhz.at("performance"), 3300.0);
  VI_CHECK(no_gpu.notes.empty());
  const auto between = summarize(log, kQ0 + 1, kQ0 + 2, synthetic_topology());
  VI_REQUIRE(between.notes.size() == 1);
  VI_CHECK_EQ(between.notes[0], std::string("pdh: no sample inside the window"));
}

VI_TEST(summarize_battery_watts_on_dc_only) {
  TelemetryLog log;
  log.qpc_freq = kFreq;
  SourceInfo b;
  b.kind = SourceKind::Battery;
  b.available = true;
  b.hz = 1;
  for (const char* c : battery::kChannels) b.channels.push_back(c);
  log.sources.push_back(b);
  const auto add = [&](int64_t q, double ac, double rate_mw) {
    RawSample s;
    s.kind = SourceKind::Battery;
    s.qpc = q;
    s.values.assign(battery::kChannelCount, kNaN);
    s.values[0] = ac;
    s.values[8] = rate_mw;
    log.samples.push_back(std::move(s));
  };
  add(kQ0, 0.0, -12000.0);
  add(kQ0 + kFreq, 0.0, -14000.0);
  const auto dc = summarize(log, kQ0, kQ0 + 2 * kFreq, synthetic_topology());
  VI_CHECK(dc.valid);
  VI_REQUIRE(dc.ac_online.has_value());
  VI_CHECK(!*dc.ac_online);
  CHECK_REL(dc.battery_w, 13.0);
  add(kQ0 + 2 * kFreq, 1.0, 0.0);
  const auto mixed = summarize(log, kQ0, kQ0 + 3 * kFreq, synthetic_topology());
  VI_CHECK(!mixed.valid);
  const auto ac = summarize(log, kQ0 + 2 * kFreq, kQ0 + 3 * kFreq, synthetic_topology());
  VI_REQUIRE(ac.ac_online.has_value());
  VI_CHECK(*ac.ac_online);
  VI_CHECK(std::isnan(ac.battery_w));
}

VI_TEST(summarize_to_json_has_null_for_unknown) {
  const auto log = base_log();
  const auto s = summarize(log, kQ0 + 1000, kQ0 + 2000, synthetic_topology());
  vi::json::DumpOptions o;
  o.indent = 0;
  o.round_trip_doubles = true;
  const std::string text = s.to_json().dump(o);
  VI_CHECK(text.find("\"igcl_gpu\":{\"energy_j\":null") != std::string::npos);
  VI_CHECK(text.find("nan") == std::string::npos);
  VI_CHECK(text.find("\"valid\":true") != std::string::npos);
}
