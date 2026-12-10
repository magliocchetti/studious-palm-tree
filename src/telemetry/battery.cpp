// BatterySource: AC state, battery charge and charge/discharge rate, unelevated, 1 Hz.
//   GetSystemPowerStatus: ACLineStatus / BatteryLifePercent / SystemStatusFlag (it has NO rate field).
//   CallNtPowerInformation(SystemBatteryState): SYSTEM_BATTERY_STATE (winnt.h), whose Rate (mW) "should be treated
//   as a LONG as it can contain negative values" (learn.microsoft.com/windows/win32/api/winnt/
//   ns-winnt-system_battery_state). On AC the rate is 0 when not charging; on DC it is refreshed by firmware
//   (ACPI _BST) at an unknown cadence, so it is a coarse whole-system signal (research).
#include <windows.h>
#include <powerbase.h>

#include <cmath>

#include "internal.h"
#include "vi/core/timer.h"
#include "vi/telemetry/sources.h"

namespace vi::telemetry {
namespace battery {

double decode_rate_mw(uint32_t raw) {
  constexpr uint32_t kUnknownRate = 0x80000000u;  // BATTERY_UNKNOWN_RATE, poclass.h:429
  if (raw == kUnknownRate) return kNaN;
  return static_cast<double>(static_cast<int32_t>(raw));
}

double discharge_watts(double rate_mw) {
  if (!std::isfinite(rate_mw) || rate_mw >= 0) return kNaN;
  return -rate_mw / 1000.0;
}

}  // namespace battery

namespace {

static_assert(battery::kChannelCount == 9);

class BatterySource final : public Source {
 public:
  ~BatterySource() override { close(); }
  SourceKind kind() const override { return SourceKind::Battery; }

  SourceInfo open() override {
    SourceInfo info;
    info.kind = SourceKind::Battery;
    info.meta = json::Value::object();
    RawSample probe;
    if (!sample(probe)) {
      info.reason = last_error_;
      return info;
    }
    for (const char* c : battery::kChannels) info.channels.push_back(c);
    info.meta["rate_semantics"] = "SYSTEM_BATTERY_STATE.Rate as signed LONG mW: >0 charging, <0 discharging";
    info.meta["battery_present"] = probe.values[3] == 1.0;
    info.version = "GetSystemPowerStatus + CallNtPowerInformation(SystemBatteryState)";
    info.available = true;
    return info;
  }

  bool sample(RawSample& out) override {
    SYSTEM_POWER_STATUS ps{};
    SYSTEM_BATTERY_STATE bs{};
    const int64_t q0 = qpc_now();
    const BOOL ok_ps = GetSystemPowerStatus(&ps);
    const LONG nt = CallNtPowerInformation(SystemBatteryState, nullptr, 0, &bs, sizeof bs);
    const int64_t q1 = qpc_now();
    if (!ok_ps && nt != 0) {
      last_error_ = "GetSystemPowerStatus and CallNtPowerInformation(SystemBatteryState) both failed";
      return false;
    }
    out.kind = SourceKind::Battery;
    out.qpc = q0 + (q1 - q0) / 2;
    out.source_time_s = static_cast<double>(out.qpc) / static_cast<double>(qpc_frequency());  // no device clock
    out.values.assign(battery::kChannelCount, kNaN);
    auto& v = out.values;
    if (ok_ps) {
      if (ps.ACLineStatus == 0 || ps.ACLineStatus == 1) v[0] = ps.ACLineStatus;
      if (ps.BatteryLifePercent != 255) v[1] = ps.BatteryLifePercent;
      v[2] = (ps.SystemStatusFlag & 1) ? 1.0 : 0.0;
    }
    if (nt == 0) {
      v[3] = bs.BatteryPresent ? 1.0 : 0.0;
      v[4] = bs.Charging ? 1.0 : 0.0;
      v[5] = bs.Discharging ? 1.0 : 0.0;
      if (bs.BatteryPresent) {
        v[6] = static_cast<double>(bs.MaxCapacity);
        v[7] = static_cast<double>(bs.RemainingCapacity);
        v[8] = battery::decode_rate_mw(bs.Rate);
      }
    }
    return true;
  }

  void close() override {}

 private:
  std::string last_error_;
};

}  // namespace

std::unique_ptr<Source> make_battery_source() { return std::make_unique<BatterySource>(); }

}  // namespace vi::telemetry
