#include "vi/runtime/probe.h"

#include <windows.h>
#include <powrprof.h>

#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "vi/core/log.h"
#include "vi/runtime/cpuid.h"
#include "vi/runtime/guest_memory.h"
#include "vi/runtime/topology.h"

namespace vi::runtime {
namespace {

std::string narrow(const wchar_t* w) {
  if (!w) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1) return {};
  std::string s(static_cast<size_t>(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}

std::string guid_string(const GUID& g) {
  char b[64];
  std::snprintf(b, sizeof b, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", static_cast<unsigned long>(g.Data1),
                g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6],
                g.Data4[7]);
  return b;
}

const char* effective_mode_name(EFFECTIVE_POWER_MODE m) {
  switch (m) {
    case EffectivePowerModeBatterySaver: return "battery_saver";  // == EnergySaverHighSavings
    case EffectivePowerModeBetterBattery: return "better_battery";  // == EnergySaverStandard
    case EffectivePowerModeBalanced: return "balanced";
    case EffectivePowerModeHighPerformance: return "high_performance";
    case EffectivePowerModeMaxPerformance: return "max_performance";
    case EffectivePowerModeGameMode: return "game_mode";
    case EffectivePowerModeMixedReality: return "mixed_reality";
    default: return "unknown";
  }
}

struct ModeCapture {
  HANDLE event = nullptr;
  EFFECTIVE_POWER_MODE mode = EffectivePowerModeBalanced;
  LONG got = 0;
};

VOID WINAPI on_effective_mode(EFFECTIVE_POWER_MODE mode, VOID* ctx) {
  auto* c = static_cast<ModeCapture*>(ctx);
  if (InterlockedCompareExchange(&c->got, 1, 0) == 0) {
    c->mode = mode;
    SetEvent(c->event);
  }
}

}  // namespace

json::Value probe_memory() {
  json::Value v;
  MEMORYSTATUSEX ms{};
  ms.dwLength = sizeof ms;
  if (GlobalMemoryStatusEx(&ms)) {
    v["memory_load_percent"] = static_cast<uint64_t>(ms.dwMemoryLoad);
    v["total_phys"] = static_cast<uint64_t>(ms.ullTotalPhys);
    v["avail_phys"] = static_cast<uint64_t>(ms.ullAvailPhys);
    v["total_page_file"] = static_cast<uint64_t>(ms.ullTotalPageFile);
    v["avail_page_file"] = static_cast<uint64_t>(ms.ullAvailPageFile);
    v["total_virtual"] = static_cast<uint64_t>(ms.ullTotalVirtual);
    v["avail_virtual"] = static_cast<uint64_t>(ms.ullAvailVirtual);
  }
  ULONGLONG installed_kb = 0;
  if (GetPhysicallyInstalledSystemMemory(&installed_kb)) v["installed_bytes"] = static_cast<uint64_t>(installed_kb) * 1024u;
  v["page_size"] = static_cast<uint64_t>(page_size());
  v["allocation_granularity"] = static_cast<uint64_t>(allocation_granularity());
  char hex[32];
  std::snprintf(hex, sizeof hex, "0x%llx", static_cast<unsigned long long>(user_address_min()));
  v["user_address_min"] = hex;
  std::snprintf(hex, sizeof hex, "0x%llx", static_cast<unsigned long long>(user_address_max()));
  v["user_address_max"] = hex;
  v["large_pages"] = to_json(query_large_pages());
  return v;
}

json::Value probe_power() {
  json::Value v;
  SYSTEM_POWER_STATUS ps{};
  if (GetSystemPowerStatus(&ps)) {
    // ACLineStatus: 0 offline, 1 online, 255 unknown. BatteryFlag 128 = no system battery.
    v["ac_line_status"] = ps.ACLineStatus == 1 ? "online" : ps.ACLineStatus == 0 ? "offline" : "unknown";
    v["battery_flag"] = static_cast<uint64_t>(ps.BatteryFlag);
    v["battery_present"] = (ps.BatteryFlag & 128) == 0 && ps.BatteryFlag != 255;
    if (ps.BatteryLifePercent != 255) v["battery_percent"] = static_cast<uint64_t>(ps.BatteryLifePercent);
    v["battery_saver_on"] = (ps.SystemStatusFlag & 1) != 0;
    if (ps.BatteryLifeTime != static_cast<DWORD>(-1)) v["battery_life_s"] = static_cast<uint64_t>(ps.BatteryLifeTime);
  }
  GUID* scheme = nullptr;
  if (PowerGetActiveScheme(nullptr, &scheme) == ERROR_SUCCESS && scheme) {
    v["active_scheme_guid"] = guid_string(*scheme);
    DWORD size = 0;
    if (PowerReadFriendlyName(nullptr, scheme, nullptr, nullptr, nullptr, &size) == ERROR_SUCCESS && size >= sizeof(wchar_t)) {
      std::vector<wchar_t> name(size / sizeof(wchar_t) + 1, L'\0');
      if (PowerReadFriendlyName(nullptr, scheme, nullptr, nullptr, reinterpret_cast<UCHAR*>(name.data()), &size) == ERROR_SUCCESS)
        v["active_scheme_name"] = narrow(name.data());
    }
    LocalFree(scheme);
  }
  // Effective power mode: the callback fires once right after registration with the current mode. The capture
  // slot has static storage duration so a callback racing with unregistration can never touch freed memory.
  static std::mutex mu;
  static ModeCapture cap;
  std::lock_guard lock(mu);
  if (!cap.event) cap.event = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // kept for the process lifetime
  if (cap.event) {
    ResetEvent(cap.event);
    InterlockedExchange(&cap.got, 0);
    void* reg = nullptr;
    const HRESULT hr = PowerRegisterForEffectivePowerModeNotifications(EFFECTIVE_POWER_MODE_V2, &on_effective_mode, &cap, &reg);
    if (SUCCEEDED(hr) && reg) {
      if (WaitForSingleObject(cap.event, 2000) == WAIT_OBJECT_0) {
        v["effective_power_mode"] = effective_mode_name(cap.mode);
        v["effective_power_mode_raw"] = static_cast<int>(cap.mode);
      }
      PowerUnregisterFromEffectivePowerModeNotifications(reg);
    } else {
      v["effective_power_mode_error"] = vi::log::hresult_string(hr);
    }
  }
  return v;
}

json::Value probe_cpu(bool run_benchmarks) { return probe_cpu(run_benchmarks, CpuBenchConfig{}); }

json::Value probe_cpu(bool run_benchmarks, const CpuBenchConfig& bench_cfg) {
  json::Value v;
  v["topology"] = to_json(system_topology());
  v["cpuid"] = to_json(host_isa());
  v["memory"] = probe_memory();
  v["power"] = probe_power();
  if (run_benchmarks) v["bench"] = to_json(run_cpu_bench(bench_cfg));
  return v;
}

}  // namespace vi::runtime
