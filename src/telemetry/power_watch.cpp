// PowerModeSource: event-driven effective power mode (EFFECTIVE_POWER_MODE_V2) and AC/DC source changes.
// Any change inside a measurement window invalidates that window (summarize()).
#include <windows.h>
#include <powrprof.h>
#include <powersetting.h>

#include <cstring>
#include <map>
#include <mutex>
#include <string>

#include "internal.h"
#include "power_watch.h"
#include "vi/core/log.h"
#include "vi/core/timer.h"
#include "vi/runtime/probe.h"

namespace vi::telemetry::detail {

const char* effective_mode_name(int64_t mode) {
  switch (mode) {
    case EffectivePowerModeBatterySaver: return "battery_saver";
    case EffectivePowerModeBetterBattery: return "better_battery";
    case EffectivePowerModeBalanced: return "balanced";
    case EffectivePowerModeHighPerformance: return "high_performance";
    case EffectivePowerModeMaxPerformance: return "max_performance";
    case EffectivePowerModeGameMode: return "game_mode";
    case EffectivePowerModeMixedReality: return "mixed_reality";
    default: return "unknown";
  }
}

// GUID_ACDC_POWER_SOURCE data (winnt.h:19600-19610): 0 AC, 1 DC, 2 short-term DC (e.g. UPS).
const char* power_source_name(int64_t value) {
  switch (value) {
    case 0: return "ac";
    case 1: return "dc";
    case 2: return "short_term_dc";
    default: return "unknown";
  }
}

namespace {

struct Slot {
  PowerWatch::Sink sink;
  int64_t last_mode = -1;
  int64_t last_source = -1;
};

// Process-lifetime registry (intentionally never destroyed: an OS callback may arrive during static destruction).
struct Registry {
  std::mutex mu;
  uint64_t next_id = 1;
  std::map<uint64_t, Slot> slots;
};
Registry& registry() {
  static Registry* r = new Registry;
  return *r;
}

uint64_t id_of(void* ctx) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ctx)); }

void deliver(uint64_t id, PowerEventKind kind, int64_t value) {
  const int64_t q = qpc_now();
  auto& reg = registry();
  std::lock_guard lock(reg.mu);
  auto it = reg.slots.find(id);
  if (it == reg.slots.end()) return;  // stopped: late callback
  Slot& s = it->second;
  int64_t& last = kind == PowerEventKind::EffectiveMode ? s.last_mode : s.last_source;
  if (last == value) return;  // repeated notification of the same value
  PowerEvent ev;
  ev.qpc = q;
  ev.kind = kind;
  ev.old_value = last;
  ev.new_value = value;
  ev.initial = last == -1;
  const auto name = [&](int64_t v) {
    return std::string(kind == PowerEventKind::EffectiveMode ? effective_mode_name(v) : power_source_name(v));
  };
  ev.description = ev.initial ? "initial " + name(value) : name(last) + " -> " + name(value);
  last = value;
  if (s.sink) s.sink(ev);
}

VOID WINAPI on_effective_mode(EFFECTIVE_POWER_MODE mode, VOID* ctx) {
  deliver(id_of(ctx), PowerEventKind::EffectiveMode, static_cast<int64_t>(mode));
}

ULONG CALLBACK on_power_setting(PVOID ctx, ULONG type, PVOID setting) {
  if (type == PBT_POWERSETTINGCHANGE && setting) {
    const auto* s = static_cast<const POWERBROADCAST_SETTING*>(setting);
    if (IsEqualGUID(s->PowerSetting, GUID_ACDC_POWER_SOURCE) && s->DataLength >= sizeof(DWORD)) {
      DWORD v = 0;
      std::memcpy(&v, s->Data, sizeof v);
      deliver(id_of(ctx), PowerEventKind::PowerSource, static_cast<int64_t>(v));
    }
  }
  return ERROR_SUCCESS;
}

}  // namespace

PowerWatch::~PowerWatch() { stop(); }

SourceInfo PowerWatch::start(Sink sink) {
  stop();
  SourceInfo info;
  info.kind = SourceKind::PowerMode;
  info.meta = json::Value::object();
  info.meta["initial_snapshot"] = runtime::probe_power();
  {
    auto& reg = registry();
    std::lock_guard lock(reg.mu);
    id_ = reg.next_id++;
    reg.slots[id_].sink = std::move(sink);
  }
  void* ctx = reinterpret_cast<void*>(static_cast<uintptr_t>(id_));
  const HRESULT hr = PowerRegisterForEffectivePowerModeNotifications(EFFECTIVE_POWER_MODE_V2, &on_effective_mode, ctx,
                                                                     &mode_reg_);
  if (FAILED(hr)) mode_reg_ = nullptr;
  info.meta["effective_mode_registration"] = SUCCEEDED(hr) ? std::string("ok") : log::hresult_string(hr);

  DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS params{};
  params.Callback = &on_power_setting;
  params.Context = ctx;
  HPOWERNOTIFY h = nullptr;
  const DWORD err = PowerSettingRegisterNotification(&GUID_ACDC_POWER_SOURCE, DEVICE_NOTIFY_CALLBACK, &params, &h);
  source_reg_ = err == ERROR_SUCCESS ? static_cast<void*>(h) : nullptr;
  info.meta["power_source_registration"] = err == ERROR_SUCCESS ? std::string("ok") : hex32(err);

  info.available = mode_reg_ != nullptr || source_reg_ != nullptr;
  if (!info.available) info.reason = "neither power notification could be registered";
  info.version = "EFFECTIVE_POWER_MODE_V2 + GUID_ACDC_POWER_SOURCE (event driven)";
  info.hz = 0;
  return info;
}

void PowerWatch::stop() {
  if (id_ != 0) {
    // Detach first: from here on every callback (even one already queued) is dropped by deliver().
    auto& reg = registry();
    std::lock_guard lock(reg.mu);
    reg.slots.erase(id_);
  }
  if (mode_reg_) PowerUnregisterFromEffectivePowerModeNotifications(mode_reg_);
  if (source_reg_) PowerSettingUnregisterNotification(static_cast<HPOWERNOTIFY>(source_reg_));
  mode_reg_ = nullptr;
  source_reg_ = nullptr;
  id_ = 0;
}

}  // namespace vi::telemetry::detail
