// SYSTEM_BATTERY_STATE.Rate is declared DWORD but carries a signed LONG (mW): positive = charging, negative =
// discharging, BATTERY_UNKNOWN_RATE = 0x80000000 (learn.microsoft.com/windows/win32/api/winnt/
// ns-winnt-system_battery_state; poclass.h:429). Decoding is checked on synthetic raw values, and the live source
// is checked only for sign consistency with the Charging / Discharging flags the same OS call reports.
#include <windows.h>
#include <powerbase.h>

#include <cmath>
#include <cstdio>

#include "vi/core/test.h"
#include "vi/telemetry/sources.h"

using namespace vi::telemetry;

VI_TEST(battery_rate_decodes_as_signed_long) {
  VI_CHECK_EQ(battery::decode_rate_mw(0u), 0.0);
  VI_CHECK_EQ(battery::decode_rate_mw(1500u), 1500.0);
  VI_CHECK_EQ(battery::decode_rate_mw(0xFFFFFC18u), -1000.0);  // (LONG)-1000
  VI_CHECK_EQ(battery::decode_rate_mw(0xFFFFFFFFu), -1.0);
  VI_CHECK_EQ(battery::decode_rate_mw(0x7FFFFFFFu), 2147483647.0);
  VI_CHECK(std::isnan(battery::decode_rate_mw(0x80000000u)));  // BATTERY_UNKNOWN_RATE
  // The struct field is a DWORD: a discharging rate written by the OS round-trips through the decoder.
  SYSTEM_BATTERY_STATE s{};
  s.Rate = static_cast<DWORD>(static_cast<LONG>(-12345));
  VI_CHECK_EQ(battery::decode_rate_mw(s.Rate), -12345.0);
}

VI_TEST(battery_discharge_watts_only_when_discharging) {
  VI_CHECK_EQ(battery::discharge_watts(-12345.0), 12.345);
  VI_CHECK(std::isnan(battery::discharge_watts(0.0)));
  VI_CHECK(std::isnan(battery::discharge_watts(500.0)));
  VI_CHECK(std::isnan(battery::discharge_watts(kNaN)));
}

VI_TEST(battery_live_sign_matches_charge_state) {
  auto src = make_battery_source();
  const auto info = src->open();
  VI_REQUIRE(info.available);
  VI_REQUIRE(info.channels.size() == battery::kChannelCount);
  RawSample s;
  VI_REQUIRE(src->sample(s));
  VI_REQUIRE(s.values.size() == battery::kChannelCount);
  const double present = s.values[3], charging = s.values[4], discharging = s.values[5], rate = s.values[8];
  std::printf("    ac_online=%g present=%g charging=%g discharging=%g rate_mw=%g remaining_mwh=%g\n", s.values[0],
              present, charging, discharging, rate, s.values[7]);
  if (present == 1.0 && std::isfinite(rate)) {
    if (discharging == 1.0) VI_CHECK(rate <= 0);
    if (charging == 1.0) VI_CHECK(rate >= 0);
  }
  // Same call, same moment: the AC flag of GetSystemPowerStatus matches the sample when known.
  SYSTEM_POWER_STATUS ps{};
  if (GetSystemPowerStatus(&ps) && (ps.ACLineStatus == 0 || ps.ACLineStatus == 1) && std::isfinite(s.values[0]))
    VI_CHECK_EQ(s.values[0], static_cast<double>(ps.ACLineStatus));
  src->close();
}
