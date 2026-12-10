// Environment fingerprint (read-only, unelevated) and foreign CPU time of a measurement window.
#include <windows.h>
#include <winternl.h>  // NTSTATUS / NT_SUCCESS for d3dkmthk.h
#include <d3dkmthk.h>
#include <dxgi1_6.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <powerbase.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cwctype>
#include <map>
#include <string>
#include <thread>

#include "internal.h"
#include "vi/core/fs.h"
#include "vi/core/win.h"
#include "vi/telemetry/environment.h"

namespace vi::telemetry {
namespace {

bool iequals(std::wstring_view a, std::wstring_view b) {
  return a.size() == b.size() &&
         CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool istarts_with(std::wstring_view s, std::wstring_view prefix) {
  return s.size() >= prefix.size() && iequals(s.substr(0, prefix.size()), prefix);
}

uint64_t ft64(const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

struct ProcEntry {
  uint32_t pid;
  std::wstring image;
};

std::vector<ProcEntry> process_list() {
  std::vector<ProcEntry> out;
  UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (!snap) return out;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof pe;
  for (BOOL ok = Process32FirstW(snap.get(), &pe); ok; ok = Process32NextW(snap.get(), &pe))
    out.push_back({pe.th32ProcessID, pe.szExeFile});
  return out;
}

// (create time, user + kernel CPU seconds) with PROCESS_QUERY_LIMITED_INFORMATION only.
std::optional<std::pair<uint64_t, double>> process_cpu(uint32_t pid, DWORD* error = nullptr) {
  UniqueHandle h(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  if (!h) {
    if (error) *error = GetLastError();
    return std::nullopt;
  }
  FILETIME c{}, e{}, k{}, u{};
  if (!GetProcessTimes(h.get(), &c, &e, &k, &u)) {
    if (error) *error = GetLastError();
    return std::nullopt;
  }
  return std::make_pair(ft64(c), static_cast<double>(ft64(k) + ft64(u)) * 1e-7);
}

json::Value opt_bool(const std::optional<bool>& b) { return b ? json::Value(*b) : json::Value(nullptr); }

// MsMpEng.exe is a protected process: PROCESS_QUERY_LIMITED_INFORMATION is denied unelevated, and the Process
// counter set still reports it (both observed on this machine: test_telemetry_environment takes this fallback):
// "\Process(MsMpEng)\% Processor Time" is a percentage of ONE logical processor (can exceed 100, hence
// PDH_FMT_NOCAP100) over the interval between the two collects, so CPU seconds = pct / 100 x elapsed.
std::optional<double> defender_cpu_pdh(uint32_t window_ms, std::string& err) {
  PDH_HQUERY q = nullptr;
  if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) {
    err = "PdhOpenQueryW failed";
    return std::nullopt;
  }
  std::optional<double> out;
  PDH_HCOUNTER c = nullptr;
  LONGLONG t0 = 0, t1 = 0;
  PDH_FMT_COUNTERVALUE v{};
  if (PdhAddEnglishCounterW(q, L"\\Process(MsMpEng)\\% Processor Time", 0, &c) != ERROR_SUCCESS) {
    err = "PDH Process(MsMpEng) counter unavailable";
  } else if (PdhCollectQueryDataWithTime(q, &t0) != ERROR_SUCCESS) {
    err = "PdhCollectQueryData failed";
  } else {
    std::this_thread::sleep_for(std::chrono::milliseconds(window_ms));
    if (PdhCollectQueryDataWithTime(q, &t1) != ERROR_SUCCESS) {
      err = "PdhCollectQueryData failed";
    } else if (PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &v) != ERROR_SUCCESS ||
               (v.CStatus != static_cast<DWORD>(PDH_CSTATUS_VALID_DATA) &&
                v.CStatus != static_cast<DWORD>(PDH_CSTATUS_NEW_DATA))) {
      err = "PDH Process(MsMpEng) value invalid (process restarted?)";
    } else {
      out = v.doubleValue / 100.0 * static_cast<double>(t1 - t0) * 1e-7;
    }
  }
  PdhCloseQuery(q);
  return out;
}

}  // namespace

HagsState query_hags(const Luid& adapter) {
  HagsState r;
  D3DKMT_OPENADAPTERFROMLUID open{};
  open.AdapterLuid = detail::to_win_luid(adapter);
  NTSTATUS st = D3DKMTOpenAdapterFromLuid(&open);
  if (!NT_SUCCESS(st)) {
    r.ntstatus = st;
    r.stage = "open";
    return r;
  }
  D3DKMT_WDDM_2_7_CAPS caps{};
  D3DKMT_QUERYADAPTERINFO q{};
  q.hAdapter = open.hAdapter;
  q.Type = KMTQAITYPE_WDDM_2_7_CAPS;
  q.pPrivateDriverData = &caps;
  q.PrivateDriverDataSize = sizeof caps;
  st = D3DKMTQueryAdapterInfo(&q);
  D3DKMT_CLOSEADAPTER close{};
  close.hAdapter = open.hAdapter;
  (void)D3DKMTCloseAdapter(&close);
  if (!NT_SUCCESS(st)) {
    r.ntstatus = st;
    r.stage = "query";
    return r;
  }
  r.supported = caps.HwSchSupported != 0;
  r.enabled = caps.HwSchEnabled != 0;
  r.enabled_by_default = caps.HwSchEnabledByDefault != 0;
  return r;
}

std::vector<DisplayMode> query_display_modes() {
  std::vector<DisplayMode> out;
  for (DWORD i = 0;; ++i) {
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof dd;
    if (!EnumDisplayDevicesW(nullptr, i, &dd, 0)) break;
    if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
    DEVMODEW dm{};
    dm.dmSize = sizeof dm;
    if (!EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm)) continue;
    DisplayMode m;
    m.device = to_utf8(dd.DeviceName);
    m.primary = (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
    m.width = dm.dmPelsWidth;
    m.height = dm.dmPelsHeight;
    m.bits_per_pixel = dm.dmBitsPerPel;
    m.refresh_hz = dm.dmDisplayFrequency;
    out.push_back(std::move(m));
  }
  return out;
}

OsBuild query_os_build() {
  OsBuild b;
  // RtlGetVersion (ntdll; learn.microsoft.com/windows-hardware/drivers/ddi/wdm/nf-wdm-rtlgetversion) is not
  // subject to the GetVersionEx manifest shim. It is not declared in the user-mode SDK, hence GetProcAddress.
  using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
    if (auto fn = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")))) {
      RTL_OSVERSIONINFOW vi{};
      vi.dwOSVersionInfoSize = sizeof vi;
      if (fn(&vi) == 0) {
        b.major = vi.dwMajorVersion;
        b.minor = vi.dwMinorVersion;
        b.build = vi.dwBuildNumber;
        b.source = "RtlGetVersion";
      }
    }
  }
  constexpr const wchar_t* kKey = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
  DWORD ubr = 0, size = sizeof ubr;
  if (RegGetValueW(HKEY_LOCAL_MACHINE, kKey, L"UBR", RRF_RT_REG_DWORD, nullptr, &ubr, &size) == ERROR_SUCCESS)
    b.ubr = ubr;
  if (b.source.empty()) {
    wchar_t buf[32] = {};
    DWORD bytes = sizeof buf;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, kKey, L"CurrentBuildNumber", RRF_RT_REG_SZ, nullptr, buf, &bytes) ==
        ERROR_SUCCESS) {
      b.build = static_cast<uint32_t>(std::wcstoul(buf, nullptr, 10));
      b.source = "registry";
    }
  }
  return b;
}

json::Value EnvironmentFingerprint::to_json() const {
  json::Value v = json::Value::object();
  v["adapter_luid"] = to_string(adapter_luid);
  v["adapter_description"] = adapter_description;
  v["umd_version"] = umd_version;
  json::Value h = json::Value::object();
  h["supported"] = opt_bool(hags.supported);
  h["enabled"] = opt_bool(hags.enabled);
  h["enabled_by_default"] = opt_bool(hags.enabled_by_default);
  h["ntstatus"] = detail::hex32(static_cast<uint32_t>(hags.ntstatus));
  h["failed_stage"] = hags.stage;
  h["query"] = "D3DKMTQueryAdapterInfo(KMTQAITYPE_WDDM_2_7_CAPS = 70)";
  v["hags"] = h;
  json::Value os_v = json::Value::object();
  os_v["version"] = std::to_string(os.major) + "." + std::to_string(os.minor) + "." + std::to_string(os.build) +
                    (os.ubr ? "." + std::to_string(*os.ubr) : std::string());
  os_v["source"] = os.source;
  os_v["ubr_source"] = os.ubr ? "registry (UBR)" : "unavailable";
  v["os"] = os_v;
  json::Value p = json::Value::object();
  p["ac_online"] = opt_bool(ac_online);
  p["battery_present"] = opt_bool(battery_present);
  p["battery_charging"] = opt_bool(battery_charging);
  p["battery_saver_on"] = opt_bool(battery_saver_on);
  p["battery_percent"] = battery_percent ? json::Value(static_cast<uint64_t>(*battery_percent)) : json::Value(nullptr);
  v["power"] = p;
  json::Value d = json::Value::array();
  for (const auto& m : displays) {
    json::Value x = json::Value::object();
    x["device"] = m.device;
    x["primary"] = m.primary;
    x["width"] = static_cast<uint64_t>(m.width);
    x["height"] = static_cast<uint64_t>(m.height);
    x["bits_per_pixel"] = static_cast<uint64_t>(m.bits_per_pixel);
    x["refresh_hz"] = static_cast<uint64_t>(m.refresh_hz);
    d.push(x);
  }
  v["displays"] = d;
  v["refresh_source"] = "EnumDisplaySettingsW(ENUM_CURRENT_SETTINGS); never DwmGetCompositionTimingInfo";
  json::Value n = json::Value::object();
  n["wsl_vm_running_heuristic"] = wsl_vm_running_heuristic;
  json::Value seen = json::Value::array();
  for (const auto& s : wsl_images_seen) seen.push(s);
  n["wsl_images_seen"] = seen;
  n["heuristic_note"] = "image names vmmem / vmmemWSL are observed, not documented";
  n["defender_cpu_s"] = defender_cpu_s ? json::Value(*defender_cpu_s) : json::Value(nullptr);
  n["defender_window_ms"] = static_cast<uint64_t>(defender_window_ms);
  n["defender_source"] = defender_source;
  n["defender_error"] = defender_error;
  n["documents_on_onedrive_heuristic"] = opt_bool(documents_on_onedrive_heuristic);
  v["background_noise"] = n;
  return v;
}

EnvironmentFingerprint query_environment(const Luid& adapter, const EnvironmentOptions& opt) {
  EnvironmentFingerprint f;
  f.adapter_luid = adapter;
  f.hags = query_hags(adapter);

  Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
  if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) && factory) {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> a;
    if (SUCCEEDED(factory->EnumAdapterByLuid(detail::to_win_luid(adapter), IID_PPV_ARGS(&a))) && a) {
      DXGI_ADAPTER_DESC1 d{};
      if (SUCCEEDED(a->GetDesc1(&d))) f.adapter_description = to_utf8(d.Description);
      // UMD version: CheckInterfaceSupport(IDXGIDevice) returns it as a.b.c.d (16 bits each), the same
      // documented query src/gpu/device.cpp uses.
      LARGE_INTEGER umd{};
      if (SUCCEEDED(a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd))) {
        const auto hi = static_cast<uint32_t>(umd.HighPart);
        const uint32_t lo = umd.LowPart;
        f.umd_version = std::to_string(hi >> 16) + "." + std::to_string(hi & 0xFFFF) + "." + std::to_string(lo >> 16) +
                        "." + std::to_string(lo & 0xFFFF);
      }
    }
  }

  f.os = query_os_build();

  SYSTEM_POWER_STATUS ps{};
  if (GetSystemPowerStatus(&ps)) {
    if (ps.ACLineStatus == 0 || ps.ACLineStatus == 1) f.ac_online = ps.ACLineStatus == 1;
    if (ps.BatteryLifePercent != 255) f.battery_percent = ps.BatteryLifePercent;
    f.battery_saver_on = (ps.SystemStatusFlag & 1) != 0;
  }
  SYSTEM_BATTERY_STATE bs{};
  if (CallNtPowerInformation(SystemBatteryState, nullptr, 0, &bs, sizeof bs) == 0) {
    f.battery_present = bs.BatteryPresent != 0;
    f.battery_charging = bs.Charging != 0;
  }

  f.displays = query_display_modes();

  if (const auto docs = vi::fs::known_folder(vi::fs::KnownFolder::Documents))
    f.documents_on_onedrive_heuristic = vi::fs::is_under_onedrive(*docs);

  std::optional<uint32_t> defender_pid;
  for (const auto& p : process_list()) {
    if (iequals(p.image, L"vmmem") || iequals(p.image, L"vmmemWSL")) {
      f.wsl_vm_running_heuristic = true;
      f.wsl_images_seen.push_back(to_utf8(p.image));
    }
    if (iequals(p.image, L"MsMpEng.exe")) defender_pid = p.pid;
  }
  if (opt.measure_defender) {
    f.defender_window_ms = opt.defender_window_ms;
    if (!defender_pid) {
      f.defender_error = "MsMpEng.exe not running";
    } else {
      DWORD err = 0;
      const auto a = process_cpu(*defender_pid, &err);
      if (!a) {
        // Protected process: fall back to the Process counter set (no handle needed).
        std::string pdh_err;
        f.defender_cpu_s = defender_cpu_pdh(opt.defender_window_ms, pdh_err);
        if (f.defender_cpu_s) f.defender_source = "pdh \\Process(MsMpEng)\\% Processor Time";
        else f.defender_error = "process handle: " + win32_error_string(err) + "; pdh: " + pdh_err;
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(opt.defender_window_ms));
        const auto b = process_cpu(*defender_pid, &err);
        if (!b || b->first != a->first) {
          f.defender_error = "MsMpEng.exe restarted or became inaccessible";
        } else {
          f.defender_cpu_s = b->second - a->second;
          f.defender_source = "GetProcessTimes";
        }
      }
    }
  }
  return f;
}

// ---- ForeignCpuSampler ----------------------------------------------------------------------------------------

ForeignCpuSampler::ForeignCpuSampler() : ForeignCpuSampler(Options{}) {}
ForeignCpuSampler::ForeignCpuSampler(Options opt) : opt_(std::move(opt)) {}

namespace {

bool excluded(const ProcEntry& p, const ForeignCpuSampler::Options& o) {
  if (p.pid == 0) return true;  // System Idle Process: idle time, not work
  if (std::find(o.exclude_pids.begin(), o.exclude_pids.end(), p.pid) != o.exclude_pids.end()) return true;
  for (const auto& pre : o.exclude_image_prefixes)
    if (istarts_with(p.image, to_wide(pre))) return true;
  return false;
}

}  // namespace

void ForeignCpuSampler::begin() {
  begin_.clear();
  begin_denied_ = 0;
  FILETIME now{};
  GetSystemTimeAsFileTime(&now);  // before the snapshot: anything created later started inside the window
  begin_time_ = ft64(now);
  for (const auto& p : process_list()) {
    if (excluded(p, opt_)) continue;  // never opened
    if (const auto t = process_cpu(p.pid)) begin_.push_back({p.pid, t->first, t->second});
    else ++begin_denied_;
  }
  begun_ = true;
}

ForeignCpuSampler::Result ForeignCpuSampler::end() {
  Result r;
  if (!begun_) return r;
  std::map<uint32_t, const Entry*> before;
  for (const auto& e : begin_) before[e.pid] = &e;
  // Every begin() entry is classified exactly once: measured (same pid AND creation time at end), denied (its pid is
  // still listed but can no longer be read: unknown), or exited (pid gone, or now a different process).
  std::map<uint32_t, bool> accounted;
  for (const auto& p : process_list()) {
    if (excluded(p, opt_)) {
      ++r.excluded;
      continue;
    }
    const auto it = before.find(p.pid);
    const auto t = process_cpu(p.pid);
    if (!t) {
      ++r.denied;
      if (it != before.end()) accounted[p.pid] = true;  // same pid, identity unknown: not counted as exited
      continue;
    }
    if (it != before.end() && it->second->create_time == t->first) {
      accounted[p.pid] = true;
      r.foreign_cpu_s += std::max(0.0, t->second - it->second->cpu_s);
      ++r.measured;
    } else if (t->first >= begin_time_) {
      // Created inside the window (possibly reusing a PID): its whole CPU time belongs to the window.
      r.foreign_cpu_s += t->second;
      ++r.started_during;
    } else {
      // Existed before begin() but was not measured then (access denied at begin): unknown, never guessed.
      ++r.denied;
    }
  }
  for (const auto& e : begin_)
    if (!accounted.count(e.pid)) ++r.exited_during;
  return r;
}

json::Value ForeignCpuSampler::Result::to_json() const {
  json::Value v = json::Value::object();
  v["foreign_cpu_s"] = foreign_cpu_s;
  v["measured"] = static_cast<uint64_t>(measured);
  v["denied_unknown"] = static_cast<uint64_t>(denied);
  v["started_during"] = static_cast<uint64_t>(started_during);
  v["exited_during"] = static_cast<uint64_t>(exited_during);
  v["excluded"] = static_cast<uint64_t>(excluded);
  return v;
}

}  // namespace vi::telemetry
