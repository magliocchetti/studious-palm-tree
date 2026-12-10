// IGCL gpu*Limited flags are plain bools with no bSupported bit (igcl_api.h:6508-6524 in PresentMon v2.6.1):
// a raw false without corroboration from ctlFrequencyGetState must become false_or_unsupported, and a raw true
// needs a matching throttle reason (or tdp < request for power / thermal) to become a 'limited' verdict.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "vi/core/test.h"
#include "vi/runtime/topology.h"
#include "vi/telemetry/sources.h"
#include "vi/telemetry/telemetry.h"

using namespace vi::telemetry;
using igcl::LimitKind;
using igcl::LimitVerdict;

namespace {

igcl::FreqState state(double request, double tdp, double reasons) {
  igcl::FreqState s;
  s.request_mhz = request;
  s.tdp_mhz = tdp;
  s.actual_mhz = std::isfinite(tdp) ? std::min(request, tdp) : kNaN;
  s.throttle_reasons = reasons;
  return s;
}

}  // namespace

VI_TEST(flags_false_without_corroboration_is_false_or_unsupported) {
  const igcl::FreqState unknown;  // ctlFrequencyGetState unavailable
  for (LimitKind k : {LimitKind::Power, LimitKind::Temperature, LimitKind::Current, LimitKind::Voltage,
                      LimitKind::Utilization})
    VI_CHECK(igcl::limit_verdict(k, 0.0, unknown) == LimitVerdict::FalseOrUnsupported);
  // Reasons known but clocks unknown (negative = "not known" per ctl_freq_state_t): power stays uncorroborated.
  VI_CHECK(igcl::limit_verdict(LimitKind::Power, 0.0, state(-1.0, -1.0, 0.0)) == LimitVerdict::FalseOrUnsupported);
  // Voltage / utilisation have no matching throttle reason: never corroborated.
  VI_CHECK(igcl::limit_verdict(LimitKind::Voltage, 0.0, state(800, 1950, 0)) == LimitVerdict::FalseOrUnsupported);
  VI_CHECK(igcl::limit_verdict(LimitKind::Utilization, 0.0, state(800, 1950, 0)) == LimitVerdict::FalseOrUnsupported);
  // A missing raw flag (telemetry call failed) is never a verdict either.
  VI_CHECK(igcl::limit_verdict(LimitKind::Power, kNaN, state(800, 1950, 0)) == LimitVerdict::FalseOrUnsupported);
}

VI_TEST(flags_false_with_corroboration_is_false) {
  const auto calm = state(800, 1950, 0);
  VI_CHECK(igcl::limit_verdict(LimitKind::Power, 0.0, calm) == LimitVerdict::False);
  VI_CHECK(igcl::limit_verdict(LimitKind::Temperature, 0.0, calm) == LimitVerdict::False);
  VI_CHECK(igcl::limit_verdict(LimitKind::Current, 0.0, calm) == LimitVerdict::False);
  // A raw false contradicted by the frequency state is not corroborated: false_or_unsupported.
  VI_CHECK(igcl::limit_verdict(LimitKind::Power, 0.0, state(1950, 1200, 0)) == LimitVerdict::FalseOrUnsupported);
  VI_CHECK(igcl::limit_verdict(LimitKind::Power, 0.0, state(800, 1950, igcl::kThrottleBurstPowerCap)) ==
           LimitVerdict::FalseOrUnsupported);
}

VI_TEST(flags_true_needs_corroboration) {
  VI_CHECK(igcl::limit_verdict(LimitKind::Power, 1.0, state(800, 1950, igcl::kThrottleAvgPowerCap)) ==
           LimitVerdict::True);
  VI_CHECK(igcl::limit_verdict(LimitKind::Power, 1.0, state(1950, 1200, 0)) == LimitVerdict::True);  // tdp < request
  VI_CHECK(igcl::limit_verdict(LimitKind::Power, 1.0, state(800, 1950, 0)) == LimitVerdict::TrueUncorroborated);
  VI_CHECK(igcl::limit_verdict(LimitKind::Power, 1.0, igcl::FreqState{}) == LimitVerdict::TrueUncorroborated);
  VI_CHECK(igcl::limit_verdict(LimitKind::Temperature, 1.0, state(800, 1950, igcl::kThrottleThermalLimit)) ==
           LimitVerdict::True);
  VI_CHECK(igcl::limit_verdict(LimitKind::Temperature, 1.0, state(800, 1950, igcl::kThrottleAvgPowerCap)) ==
           LimitVerdict::TrueUncorroborated);
  VI_CHECK(igcl::limit_verdict(LimitKind::Current, 1.0, state(800, 1950, igcl::kThrottleCurrentLimit)) ==
           LimitVerdict::True);
  VI_CHECK(igcl::limit_verdict(LimitKind::Voltage, 1.0, state(1950, 1200, 0xFF)) == LimitVerdict::TrueUncorroborated);
  VI_CHECK_EQ(std::string(igcl::to_string(LimitVerdict::FalseOrUnsupported)), std::string("false_or_unsupported"));
  VI_CHECK_EQ(std::string(igcl::to_string(LimitVerdict::TrueUncorroborated)), std::string("true_uncorroborated"));
}

VI_TEST(flags_power_limited_fraction_counts_corroborated_samples_only) {
  TelemetryLog log;
  log.qpc_freq = 10'000'000;
  SourceInfo ig;
  ig.kind = SourceKind::Igcl;
  ig.available = true;
  for (const char* c : igcl::kChannels) ig.channels.push_back(c);
  log.sources.push_back(ig);
  const auto ch = [](const char* n) { return igcl::channel_index(n); };
  // 8 samples in the window: 2 corroborated true (reason bit), 1 corroborated by tdp < request, 1 uncorroborated
  // true, 4 false. A 9th sample after the window end keeps the energy counter's coverage complete (the window must
  // lie inside the sampled span to be valid); counters ramp, so nothing else invalidates it.
  for (int i = 0; i < 9; ++i) {
    RawSample s;
    s.kind = SourceKind::Igcl;
    s.qpc = 1'000'000 + i * 500'000;
    s.values.assign(igcl::kChannelCount, kNaN);
    s.values[ch("timestamp_s")] = 10.0 + 0.05 * i;
    s.values[ch("gpu_energy_j")] = 0.1 * i;
    s.values[ch("gpu_freq_request_mhz")] = 1950;
    s.values[ch("gpu_freq_tdp_mhz")] = 1950;
    s.values[ch("gpu_freq_throttle_reasons")] = 0;
    s.values[ch("gpu_power_limited")] = i < 4 ? 1.0 : 0.0;
    s.values[ch("gpu_temperature_limited")] = 0.0;
    if (i < 2) s.values[ch("gpu_freq_throttle_reasons")] = igcl::kThrottleAvgPowerCap;
    if (i == 2) s.values[ch("gpu_freq_tdp_mhz")] = 1200;
    s.source_time_s = s.values[ch("timestamp_s")];
    log.samples.push_back(std::move(s));
  }
  vi::runtime::Topology topo;
  const auto sum = summarize(log, 1'000'000, 1'000'000 + 8 * 500'000 - 1, topo);
  for (const auto& r : sum.invalid_reasons) std::printf("    invalid: %s\n", r.c_str());
  VI_CHECK(sum.valid);
  VI_CHECK_EQ(sum.power_limited_frac, 3.0 / 8.0);
  VI_CHECK_EQ(sum.power_limited_uncorroborated_frac, 1.0 / 8.0);
  VI_CHECK_EQ(sum.tdp_below_request_frac, 1.0 / 8.0);
  VI_CHECK_EQ(sum.thermal_limited_frac, 0.0);  // no raw temperature flag was raised
}
