#pragma once
// PowerModeSource (private): effective-power-mode and AC/DC change notifications, delivered as PowerEvents.
#include <cstdint>
#include <functional>

#include "vi/core/json.h"
#include "vi/telemetry/telemetry.h"

namespace vi::telemetry::detail {

// Registers PowerRegisterForEffectivePowerModeNotifications(EFFECTIVE_POWER_MODE_V2) and
// PowerSettingRegisterNotification(GUID_ACDC_POWER_SOURCE, DEVICE_NOTIFY_CALLBACK). Both deliver the CURRENT value
// right after registration (learn.microsoft.com, PowerSettingRegisterNotification remarks): that first value is
// reported as an initial event, later different values as changes.
//
// The OS callback context is an integer id looked up in a process-lifetime registry, never a pointer to this
// object, so a callback that races with stop() can never touch freed memory (the documentation does not say
// whether unregistration waits for in-flight callbacks).
class PowerWatch {
 public:
  using Sink = std::function<void(const PowerEvent&)>;
  PowerWatch() = default;
  ~PowerWatch();  // stop()
  PowerWatch(const PowerWatch&) = delete;
  PowerWatch& operator=(const PowerWatch&) = delete;

  // Returns the SourceInfo of the PowerMode source (available when at least one registration succeeded).
  SourceInfo start(Sink sink);
  void stop();

 private:
  uint64_t id_ = 0;
  void* mode_reg_ = nullptr;
  void* source_reg_ = nullptr;
};

const char* effective_mode_name(int64_t mode);
const char* power_source_name(int64_t value);

}  // namespace vi::telemetry::detail
