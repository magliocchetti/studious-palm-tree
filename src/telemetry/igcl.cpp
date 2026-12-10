// IgclSource: Intel Graphics Control Library telemetry (GPU energy, clock, activity, throttle state), unelevated.
//
// Header: igcl_api.h of the promoted PresentMon v2.6.1 (Intel licence, header only, never committed; compiled in
// only when present: VI_TELEMETRY_HAVE_IGCL). Runtime: the driver-installed %SystemRoot%\System32\ControlLib.dll
// (1.2.291.0 with driver 32.0.101.8860 on this machine, research).
//
// Security: our own loader, NOT the upstream cApiWrapper (whose _DEBUG path adds the application directory to the
// DLL search, a DLL-planting risk): the System32 file is Authenticode-verified (WinVerifyTrust) and refused when
// unsigned/invalid, then loaded with LOAD_LIBRARY_SEARCH_SYSTEM32 only, and the loaded module's path is checked
// to be the verified file. ctlPowerTelemetryGetV2 is never bound: ControlLib 1.2.291.0 does not export it.
//
// Measured behaviour (research, unelevated; re-observed with vi_telemetry_probe --list-sources and
// test_telemetry_igcl_live on 2026-12-09): ctlInit(USE_LEVEL_ZERO) succeeds; supported telemetry items are
// timeStamp, gpuEnergyCounter, gpuCurrentClockFrequency and the three activity counters; GPU temperature, voltage,
// VRAM fields etc. are bSupported=false; 2 frequency domains (GPU, MEDIA), 3 engine groups, 0 temperature
// sensors, 0 power domains. Every field is still gated at run time on bSupported, CTL_DATA_TYPE_DOUBLE and the
// expected unit: drivers change.
#include <windows.h>
#include <setupapi.h>
#include <initguid.h>
#include <devguid.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "internal.h"
#include "vi/core/timer.h"
#include "vi/core/win.h"
#include "vi/telemetry/sources.h"

#ifndef VI_TELEMETRY_HAVE_IGCL
#define VI_TELEMETRY_HAVE_IGCL 0
#endif
#if VI_TELEMETRY_HAVE_IGCL
#include <igcl_api.h>
#endif

namespace vi::telemetry {
namespace igcl {

bool compiled_in() { return VI_TELEMETRY_HAVE_IGCL != 0; }

const char* to_string(LimitVerdict v) {
  switch (v) {
    case LimitVerdict::False: return "false";
    case LimitVerdict::FalseOrUnsupported: return "false_or_unsupported";
    case LimitVerdict::True: return "true";
    case LimitVerdict::TrueUncorroborated: return "true_uncorroborated";
  }
  return "unknown";
}

LimitVerdict limit_verdict(LimitKind kind, double raw_flag, const FreqState& gpu) {
  const bool reasons_known = std::isfinite(gpu.throttle_reasons) && gpu.throttle_reasons >= 0;
  const uint32_t reasons = reasons_known ? static_cast<uint32_t>(gpu.throttle_reasons) : 0u;
  // ctl_freq_state_t: "A negative value indicates that this property is not known."
  const bool clocks_known = std::isfinite(gpu.tdp_mhz) && std::isfinite(gpu.request_mhz) && gpu.tdp_mhz >= 0 &&
                            gpu.request_mhz >= 0;
  const bool tdp_below_request = clocks_known && gpu.tdp_mhz < gpu.request_mhz;
  uint32_t bits = 0;
  bool tdp_matters = false;
  switch (kind) {
    case LimitKind::Power:
      bits = kThrottleAvgPowerCap | kThrottleBurstPowerCap;
      tdp_matters = true;  // tdp "fluctuates dynamically based on the power and thermal limits"
      break;
    case LimitKind::Temperature:
      bits = kThrottleThermalLimit;
      tdp_matters = true;
      break;
    case LimitKind::Current:
      bits = kThrottleCurrentLimit;
      break;
    case LimitKind::Voltage:
    case LimitKind::Utilization:
      bits = 0;  // no matching throttle reason: never corroborated
      break;
  }
  const bool confirms_true = (bits != 0 && (reasons & bits) != 0) || (tdp_matters && tdp_below_request);
  const bool confirms_false = bits != 0 && reasons_known && (reasons & bits) == 0 && (!tdp_matters || (clocks_known && !tdp_below_request));
  if (!std::isfinite(raw_flag)) return LimitVerdict::FalseOrUnsupported;
  if (raw_flag != 0) return confirms_true ? LimitVerdict::True : LimitVerdict::TrueUncorroborated;
  return confirms_false ? LimitVerdict::False : LimitVerdict::FalseOrUnsupported;
}

// Same thresholds as PresentMon v2.6.1 IgclControlLibCompatibility.cpp:28-60 (MIT): pre-hotfix < 1.2.269.269,
// zesInit-only >= 1.3.
bool is_pre_hotfix(FileVersion v) {
  if (v.major != 1) return v.major < 1;
  if (v.minor != 2) return v.minor < 2;
  if (v.build != 269) return v.build < 269;
  return v.priv < 269;
}

bool is_zes_init_only(FileVersion v) { return v.major > 1 || (v.major == 1 && v.minor >= 3); }

bool versions_mismatched(std::span<const FileVersion> versions) {
  bool pre = false, zes = false;
  for (const auto& v : versions) {
    pre = pre || is_pre_hotfix(v);
    zes = zes || is_zes_init_only(v);
  }
  return pre && zes;
}

std::string to_string(const FileVersion& v) {
  return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.build) + "." +
         std::to_string(v.priv);
}

}  // namespace igcl

namespace {

#if VI_TELEMETRY_HAVE_IGCL

std::optional<igcl::FileVersion> file_version(const std::wstring& path) {
  DWORD ignored = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
  if (size == 0) return std::nullopt;
  std::vector<std::byte> buf(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, buf.data())) return std::nullopt;
  VS_FIXEDFILEINFO* fi = nullptr;
  UINT len = 0;
  if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fi), &len) || !fi || len < sizeof(*fi))
    return std::nullopt;
  igcl::FileVersion v;
  v.major = HIWORD(fi->dwFileVersionMS);
  v.minor = LOWORD(fi->dwFileVersionMS);
  v.build = HIWORD(fi->dwFileVersionLS);
  v.priv = LOWORD(fi->dwFileVersionLS);
  return v;
}

std::optional<std::wstring> reg_string(HKEY key, const wchar_t* name) {
  DWORD type = 0, bytes = 0;
  if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) return std::nullopt;
  if (type != REG_SZ && type != REG_EXPAND_SZ) return std::nullopt;
  std::wstring v(bytes / sizeof(wchar_t) + 1, L'\0');
  DWORD got = static_cast<DWORD>(v.size() * sizeof(wchar_t));
  if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(v.data()), &got) != ERROR_SUCCESS)
    return std::nullopt;
  v.resize(got / sizeof(wchar_t));
  while (!v.empty() && v.back() == L'\0') v.pop_back();
  if (v.empty()) return std::nullopt;
  if (type == REG_EXPAND_SZ) {
    const DWORD n = ExpandEnvironmentStringsW(v.c_str(), nullptr, 0);
    if (n == 0) return std::nullopt;
    std::wstring x(n, L'\0');
    if (ExpandEnvironmentStringsW(v.c_str(), x.data(), n) == 0) return std::nullopt;
    while (!x.empty() && x.back() == L'\0') x.pop_back();
    v = std::move(x);
  }
  return v;
}

// The mixed-runtime guard: ControlApiPath of every present display adapter (SetupDiOpenDevRegKey DIREG_DRV,
// read-only) and its file version. Like PresentMon, an enumeration failure or a ControlApiPath that does not
// resolve to a versioned file is treated as "unsafe to init".
std::expected<std::vector<igcl::FileVersion>, std::string> collect_control_api_versions() {
  HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
  if (set == INVALID_HANDLE_VALUE)
    return std::unexpected("SetupDiGetClassDevsW(display) failed: " + win32_error_string(GetLastError()));
  std::vector<igcl::FileVersion> out;
  std::string error;
  for (DWORD i = 0;; ++i) {
    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof dev;
    if (!SetupDiEnumDeviceInfo(set, i, &dev)) {
      if (GetLastError() != ERROR_NO_MORE_ITEMS) error = "SetupDiEnumDeviceInfo failed";
      break;
    }
    HKEY key = SetupDiOpenDevRegKey(set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) continue;
    const auto path = reg_string(key, L"ControlApiPath");
    RegCloseKey(key);
    if (!path) continue;
    std::error_code ec;
    if (!std::filesystem::exists(*path, ec)) {
      error = "a display adapter's ControlApiPath does not exist";
      break;
    }
    const auto v = file_version(*path);
    if (!v) {
      error = "a display adapter's ControlApiPath has no file version";
      break;
    }
    out.push_back(*v);
  }
  SetupDiDestroyDeviceInfoList(set);
  if (!error.empty()) return std::unexpected(error);
  return out;
}

std::wstring system32_controllib_path() {
  wchar_t dir[MAX_PATH] = {};
  const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return {};
  return std::wstring(dir, n) + L"\\ControlLib.dll";
}

// Layout sentinels (MSVC x64, PresentMon v2.6.1 igcl_api.h; ctl_power_telemetry_t = 1024 also matches the
// research's ctypes computation). A header update that changes them must be reviewed before use.
static_assert(sizeof(ctl_power_telemetry_t) == 1024);
static_assert(sizeof(ctl_oc_telemetry_item_t) == 24);
static_assert(sizeof(ctl_freq_state_t) == 56);
static_assert(sizeof(ctl_freq_properties_t) == 32);
static_assert(sizeof(ctl_engine_stats_t) == 24);
static_assert(sizeof(ctl_engine_properties_t) == 12);
static_assert(sizeof(ctl_init_args_t) == 36);
static_assert(sizeof(ctl_device_adapter_properties_t) == 320);
static_assert(offsetof(ctl_power_telemetry_t, gpuPowerLimited) == 200);
static_assert(CTL_FREQ_THROTTLE_REASON_FLAG_AVE_PWR_CAP == igcl::kThrottleAvgPowerCap);
static_assert(CTL_FREQ_THROTTLE_REASON_FLAG_BURST_PWR_CAP == igcl::kThrottleBurstPowerCap);
static_assert(CTL_FREQ_THROTTLE_REASON_FLAG_CURRENT_LIMIT == igcl::kThrottleCurrentLimit);
static_assert(CTL_FREQ_THROTTLE_REASON_FLAG_THERMAL_LIMIT == igcl::kThrottleThermalLimit);
static_assert(CTL_FREQ_THROTTLE_REASON_FLAG_PSU_ALERT == igcl::kThrottlePsuAlert);
static_assert(CTL_FREQ_THROTTLE_REASON_FLAG_SW_RANGE == igcl::kThrottleSwRange);
static_assert(CTL_FREQ_THROTTLE_REASON_FLAG_HW_RANGE == igcl::kThrottleHwRange);
static_assert(CTL_MAKE_VERSION(CTL_IMPL_MAJOR_VERSION, CTL_IMPL_MINOR_VERSION) == CTL_MAKE_VERSION(1, 1));
static_assert(igcl::kChannelCount == 27);

template <class Fn>
Fn bind(HMODULE m, const char* name) {
  return reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(m, name)));
}

constexpr size_t ch(std::string_view n) {
  const size_t i = igcl::channel_index(n);
  return i;
}

std::string result_hex(ctl_result_t r) { return detail::hex32(static_cast<uint32_t>(r)); }

// An item is used only when it is supported, a double, AND in the unit its channel name promises (_s, _j, _mhz).
// Observed with ControlLib 1.2.291.0 (vi_telemetry_probe --list-sources, 2026-12-10): timeStamp and the three
// activity counters CTL_UNITS_TIME_SECONDS (7), gpuEnergyCounter CTL_UNITS_ENERGY_JOULES (6),
// gpuCurrentClockFrequency CTL_UNITS_FREQUENCY_MHZ (0). A driver that reports another unit yields NaN (and
// meta.supported_items.<item>.accepted = false), never a silently mis-scaled value.
bool item_accepted(const ctl_oc_telemetry_item_t& it, ctl_units_t want) {
  return it.bSupported && it.type == CTL_DATA_TYPE_DOUBLE && it.units == want;
}
double item_value(const ctl_oc_telemetry_item_t& it, ctl_units_t want) {
  return item_accepted(it, want) ? it.value.datadouble : kNaN;
}

class IgclSource final : public Source {
 public:
  explicit IgclSource(std::optional<Luid> want) : want_(want) {}
  ~IgclSource() override { close(); }
  SourceKind kind() const override { return SourceKind::Igcl; }

  SourceInfo open() override {
    SourceInfo info;
    info.kind = SourceKind::Igcl;
    info.meta = json::Value::object();
    auto fail = [&](std::string why) {
      info.reason = std::move(why);
      close();
      return info;
    };

    // 1. Mixed-runtime guard (before anything is loaded).
    auto versions = collect_control_api_versions();
    if (!versions) return fail("IGCL runtime guard: " + versions.error());
    json::Value rv = json::Value::array();  // shares its container with meta (json.h aliasing)
    info.meta["control_api_runtime_versions"] = rv;
    for (const auto& v : *versions) rv.push(igcl::to_string(v));
    if (igcl::versions_mismatched(*versions))
      return fail("mixed IGCL runtimes across display adapters (pre-1.2.269.269 and 1.3+): ctlInit refused");

    // 2. Authenticode of the exact System32 file, then a System32-only load of that file. The file is pinned with a
    //    handle that denies writers and deleters (share mode FILE_SHARE_READ only) from before the signature check
    //    until after the load, so the bytes that were verified are the bytes that get mapped (no swap in between).
    const std::wstring path = system32_controllib_path();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
      return fail("ControlLib.dll is absent from System32 (no Intel graphics driver)");
    UniqueHandle pin(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!pin) return fail("cannot pin System32\\ControlLib.dll for verification: " + win32_error_string(GetLastError()));
    const auto sig = detail::verify_file_signature(path, pin.get());
    info.meta["controllib_signature"] = sig.valid ? sig.method : std::string("invalid");
    if (!sig.valid) return fail("ControlLib.dll Authenticode check failed: " + sig.detail);
    lib_.reset(LoadLibraryExW(L"ControlLib.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (!lib_) return fail("LoadLibraryExW(ControlLib.dll, SYSTEM32) failed: " + win32_error_string(GetLastError()));
    // A module of the same base name loaded earlier from elsewhere would be returned as is: require the verified file.
    wchar_t loaded[MAX_PATH + 1] = {};
    const DWORD ln = GetModuleFileNameW(lib_.get(), loaded, MAX_PATH);
    if (ln == 0 || ln >= MAX_PATH ||
        CompareStringOrdinal(loaded, static_cast<int>(ln), path.c_str(), static_cast<int>(path.size()), TRUE) != CSTR_EQUAL)
      return fail("the loaded ControlLib.dll is not the verified System32 file");
    pin.reset();  // mapped: the image section now holds the verified content
    const auto fv = file_version(path);
    const std::string lib_version = fv ? igcl::to_string(*fv) : std::string("unknown");

    // 3. Entry points (ctlPowerTelemetryGetV2 deliberately never bound).
    init_ = bind<ctl_pfnInit_t>(lib_.get(), "ctlInit");
    close_ = bind<ctl_pfnClose_t>(lib_.get(), "ctlClose");
    enum_devices_ = bind<ctl_pfnEnumerateDevices_t>(lib_.get(), "ctlEnumerateDevices");
    get_props_ = bind<ctl_pfnGetDeviceProperties_t>(lib_.get(), "ctlGetDeviceProperties");
    telemetry_ = bind<ctl_pfnPowerTelemetryGet_t>(lib_.get(), "ctlPowerTelemetryGet");
    enum_freq_ = bind<ctl_pfnEnumFrequencyDomains_t>(lib_.get(), "ctlEnumFrequencyDomains");
    freq_props_ = bind<ctl_pfnFrequencyGetProperties_t>(lib_.get(), "ctlFrequencyGetProperties");
    freq_state_ = bind<ctl_pfnFrequencyGetState_t>(lib_.get(), "ctlFrequencyGetState");
    enum_engines_ = bind<ctl_pfnEnumEngineGroups_t>(lib_.get(), "ctlEnumEngineGroups");
    engine_props_ = bind<ctl_pfnEngineGetProperties_t>(lib_.get(), "ctlEngineGetProperties");
    engine_activity_ = bind<ctl_pfnEngineGetActivity_t>(lib_.get(), "ctlEngineGetActivity");
    enum_temps_ = bind<ctl_pfnEnumTemperatureSensors_t>(lib_.get(), "ctlEnumTemperatureSensors");
    enum_power_ = bind<ctl_pfnEnumPowerDomains_t>(lib_.get(), "ctlEnumPowerDomains");
    if (!init_ || !close_ || !enum_devices_ || !get_props_ || !telemetry_)
      return fail("ControlLib.dll " + lib_version + " lacks a required export (ctlInit/ctlClose/ctlEnumerateDevices/"
                  "ctlGetDeviceProperties/ctlPowerTelemetryGet)");

    // 4. ctlInit{Size, AppVersion = CTL_MAKE_VERSION(1,1), flags = CTL_INIT_FLAG_USE_LEVEL_ZERO}.
    ctl_init_args_t args{};
    args.Size = sizeof args;
    args.AppVersion = CTL_MAKE_VERSION(CTL_IMPL_MAJOR_VERSION, CTL_IMPL_MINOR_VERSION);
    args.flags = CTL_INIT_FLAG_USE_LEVEL_ZERO;
    const ctl_result_t ir = init_(&args, &api_);
    if (ir != CTL_RESULT_SUCCESS || !api_) {
      api_ = nullptr;
      return fail("ctlInit failed: " + result_hex(ir));
    }
    info.meta["ctl_supported_version"] = detail::hex32(args.SupportedVersion);

    // 5. Device: the graphics adapter whose LUID matches the sampled adapter (else the first graphics device).
    uint32_t count = 0;
    ctl_result_t r = enum_devices_(api_, &count, nullptr);
    if (r != CTL_RESULT_SUCCESS || count == 0) return fail("ctlEnumerateDevices: " + result_hex(r) + ", count " + std::to_string(count));
    std::vector<ctl_device_adapter_handle_t> devs(count);
    r = enum_devices_(api_, &count, devs.data());
    if (r != CTL_RESULT_SUCCESS) return fail("ctlEnumerateDevices(list): " + result_hex(r));
    devs.resize(count);
    json::Value dj = json::Value::array();  // shares its container with meta (json.h aliasing)
    info.meta["devices"] = dj;
    std::string dev_name;
    for (auto h : devs) {
      LUID luid{};
      ctl_device_adapter_properties_t p{};
      p.Size = sizeof p;
      p.pDeviceID = &luid;
      p.device_id_size = sizeof luid;
      if (get_props_(h, &p) != CTL_RESULT_SUCCESS) continue;
      const std::string name(p.name, strnlen(p.name, sizeof p.name));
      json::Value d = json::Value::object();
      d["name"] = name;
      d["luid"] = to_string(detail::to_luid(luid));
      d["graphics"] = p.device_type == CTL_DEVICE_TYPE_GRAPHICS;
      d["pci_device_id"] = detail::hex32(p.pci_device_id);
      d["driver_version"] = static_cast<uint64_t>(p.driver_version);
      dj.push(d);
      if (p.device_type != CTL_DEVICE_TYPE_GRAPHICS) continue;
      const bool match = want_ && detail::to_luid(luid) == *want_;
      if (!dev_ || (match && !dev_matched_)) {
        dev_ = h;
        dev_matched_ = match;
        dev_name = name;
        info.meta["luid"] = to_string(detail::to_luid(luid));
      }
    }
    if (!dev_) return fail("IGCL enumerates no graphics device");
    info.meta["device"] = dev_name;
    info.meta["device_matches_adapter_luid"] = dev_matched_;

    // 6. Frequency domains, engine groups, temperature sensors and power domains.
    if (enum_freq_ && freq_props_) {
      uint32_t n = 0;
      if (enum_freq_(dev_, &n, nullptr) == CTL_RESULT_SUCCESS && n > 0) {
        std::vector<ctl_freq_handle_t> hs(n);
        if (enum_freq_(dev_, &n, hs.data()) == CTL_RESULT_SUCCESS) {
          json::Value fj = json::Value::array();  // shares its container with meta (json.h aliasing)
          info.meta["frequency_domains"] = fj;
          for (uint32_t i = 0; i < n && i < hs.size(); ++i) {
            ctl_freq_properties_t fp{};
            fp.Size = sizeof fp;
            if (freq_props_(hs[i], &fp) != CTL_RESULT_SUCCESS) continue;
            json::Value f = json::Value::object();
            f["type"] = static_cast<int64_t>(fp.type);
            f["min_mhz"] = fp.min;
            f["max_mhz"] = fp.max;
            fj.push(f);
            if (fp.type == CTL_FREQ_DOMAIN_GPU && !freq_gpu_) freq_gpu_ = hs[i];
            if (fp.type == CTL_FREQ_DOMAIN_MEDIA && !freq_media_) freq_media_ = hs[i];
          }
        }
      }
    }
    if (enum_engines_ && engine_props_) {
      uint32_t n = 0;
      if (enum_engines_(dev_, &n, nullptr) == CTL_RESULT_SUCCESS && n > 0) {
        std::vector<ctl_engine_handle_t> hs(n);
        if (enum_engines_(dev_, &n, hs.data()) == CTL_RESULT_SUCCESS) {
          json::Value ej = json::Value::array();  // shares its container with meta (json.h aliasing)
          info.meta["engine_groups"] = ej;
          for (uint32_t i = 0; i < n && i < hs.size(); ++i) {
            ctl_engine_properties_t ep{};
            ep.Size = sizeof ep;
            if (engine_props_(hs[i], &ep) != CTL_RESULT_SUCCESS) continue;
            ej.push(static_cast<int64_t>(ep.type));
            const int et = static_cast<int>(ep.type);
            if (et >= 0 && et < 3 && !engines_[et]) engines_[et] = hs[i];
          }
        }
      }
    }
    if (enum_temps_) {
      uint32_t n = 0;
      if (enum_temps_(dev_, &n, nullptr) == CTL_RESULT_SUCCESS) info.meta["temperature_sensors"] = static_cast<uint64_t>(n);
    }
    if (enum_power_) {
      uint32_t n = 0;
      if (enum_power_(dev_, &n, nullptr) == CTL_RESULT_SUCCESS) info.meta["power_domains"] = static_cast<uint64_t>(n);
    }

    // 7. First telemetry read: proves the call works and records which items this driver supports.
    ctl_power_telemetry_t t{};
    t.Size = sizeof t;
    t.Version = 1;
    r = telemetry_(dev_, &t);
    if (r != CTL_RESULT_SUCCESS) return fail("ctlPowerTelemetryGet failed: " + result_hex(r));
    json::Value sup = json::Value::object();  // shares its container with meta (json.h aliasing)
    info.meta["supported_items"] = sup;
    // `want`: the unit a sampled item must carry (see item_accepted); nullopt for items that are only reported.
    const auto item = [&](const char* name, const ctl_oc_telemetry_item_t& it, std::optional<ctl_units_t> want) {
      json::Value v = json::Value::object();
      v["supported"] = static_cast<bool>(it.bSupported);
      v["type"] = static_cast<int64_t>(it.type);
      v["units"] = static_cast<int64_t>(it.units);
      if (want) v["accepted"] = item_accepted(it, *want);
      sup[name] = v;
    };
    item("timeStamp", t.timeStamp, CTL_UNITS_TIME_SECONDS);
    item("gpuEnergyCounter", t.gpuEnergyCounter, CTL_UNITS_ENERGY_JOULES);
    item("gpuVoltage", t.gpuVoltage, std::nullopt);
    item("gpuCurrentClockFrequency", t.gpuCurrentClockFrequency, CTL_UNITS_FREQUENCY_MHZ);
    item("gpuCurrentTemperature", t.gpuCurrentTemperature, std::nullopt);
    item("globalActivityCounter", t.globalActivityCounter, CTL_UNITS_TIME_SECONDS);
    item("renderComputeActivityCounter", t.renderComputeActivityCounter, CTL_UNITS_TIME_SECONDS);
    item("mediaActivityCounter", t.mediaActivityCounter, CTL_UNITS_TIME_SECONDS);
    item("vramEnergyCounter", t.vramEnergyCounter, std::nullopt);
    item("totalCardEnergyCounter", t.totalCardEnergyCounter, std::nullopt);
    item("gpuEffectiveClock", t.gpuEffectiveClock, std::nullopt);
    item("gpuPowerPercent", t.gpuPowerPercent, std::nullopt);
    item("gpuTemperaturePercent", t.gpuTemperaturePercent, std::nullopt);
    info.meta["limited_flags"] = "plain bools without a support bit: recorded as true / false_or_unsupported";

    for (const char* c : igcl::kChannels) info.channels.push_back(c);
    info.version = "ControlLib " + lib_version + "; sizeof(ctl_power_telemetry_t)=" +
                   std::to_string(sizeof(ctl_power_telemetry_t)) + ", ctl_oc_telemetry_item_t=" +
                   std::to_string(sizeof(ctl_oc_telemetry_item_t)) + ", ctl_freq_state_t=" +
                   std::to_string(sizeof(ctl_freq_state_t)) + ", ctl_engine_stats_t=" +
                   std::to_string(sizeof(ctl_engine_stats_t));
    info.available = true;
    return info;
  }

  bool sample(RawSample& out) override {
    if (!api_ || !dev_) return false;
    ctl_power_telemetry_t t{};
    t.Size = sizeof t;
    t.Version = 1;
    const int64_t q0 = qpc_now();
    const ctl_result_t r = telemetry_(dev_, &t);
    const int64_t q1 = qpc_now();
    if (r != CTL_RESULT_SUCCESS) return false;
    out.kind = SourceKind::Igcl;
    out.qpc = q0 + (q1 - q0) / 2;
    out.values.assign(igcl::kChannelCount, kNaN);
    auto& v = out.values;
    v[ch("timestamp_s")] = item_value(t.timeStamp, CTL_UNITS_TIME_SECONDS);
    v[ch("gpu_energy_j")] = item_value(t.gpuEnergyCounter, CTL_UNITS_ENERGY_JOULES);
    v[ch("gpu_clock_mhz")] = item_value(t.gpuCurrentClockFrequency, CTL_UNITS_FREQUENCY_MHZ);
    v[ch("global_activity_s")] = item_value(t.globalActivityCounter, CTL_UNITS_TIME_SECONDS);
    v[ch("render_compute_activity_s")] = item_value(t.renderComputeActivityCounter, CTL_UNITS_TIME_SECONDS);
    v[ch("media_activity_s")] = item_value(t.mediaActivityCounter, CTL_UNITS_TIME_SECONDS);
    // Plain bools: 1 = true, 0 = false_or_unsupported.
    v[ch("gpu_power_limited")] = t.gpuPowerLimited ? 1.0 : 0.0;
    v[ch("gpu_temperature_limited")] = t.gpuTemperatureLimited ? 1.0 : 0.0;
    v[ch("gpu_current_limited")] = t.gpuCurrentLimited ? 1.0 : 0.0;
    v[ch("gpu_voltage_limited")] = t.gpuVoltageLimited ? 1.0 : 0.0;
    v[ch("gpu_utilization_limited")] = t.gpuUtilizationLimited ? 1.0 : 0.0;
    out.source_time_s = v[ch("timestamp_s")];
    read_freq(freq_gpu_, v, ch("gpu_freq_request_mhz"));
    read_freq(freq_media_, v, ch("media_freq_request_mhz"));
    read_engine(engines_[CTL_ENGINE_GROUP_GT], v, ch("engine_gt_active_us"));
    read_engine(engines_[CTL_ENGINE_GROUP_RENDER], v, ch("engine_render_active_us"));
    read_engine(engines_[CTL_ENGINE_GROUP_MEDIA], v, ch("engine_media_active_us"));
    return true;
  }

  void close() override {
    if (api_ && close_) close_(api_);
    api_ = nullptr;
    dev_ = nullptr;
    dev_matched_ = false;
    freq_gpu_ = freq_media_ = nullptr;
    for (auto& e : engines_) e = nullptr;
    lib_.reset();
  }

 private:
  // request, tdp, efficient, actual, throttleReasons at [first, first + 5).
  void read_freq(ctl_freq_handle_t h, std::vector<double>& v, size_t first) {
    if (!h || !freq_state_) return;
    ctl_freq_state_t s{};
    s.Size = sizeof s;
    if (freq_state_(h, &s) != CTL_RESULT_SUCCESS) return;
    v[first + 0] = s.request;
    v[first + 1] = s.tdp;
    v[first + 2] = s.efficient;
    v[first + 3] = s.actual;
    v[first + 4] = static_cast<double>(s.throttleReasons);
  }
  // activeTime, timestamp at [first, first + 2).
  void read_engine(ctl_engine_handle_t h, std::vector<double>& v, size_t first) {
    if (!h || !engine_activity_) return;
    ctl_engine_stats_t s{};
    s.Size = sizeof s;
    if (engine_activity_(h, &s) != CTL_RESULT_SUCCESS) return;
    v[first + 0] = static_cast<double>(s.activeTime);
    v[first + 1] = static_cast<double>(s.timestamp);
  }

  std::optional<Luid> want_;
  UniqueModule lib_;
  ctl_pfnInit_t init_ = nullptr;
  ctl_pfnClose_t close_ = nullptr;
  ctl_pfnEnumerateDevices_t enum_devices_ = nullptr;
  ctl_pfnGetDeviceProperties_t get_props_ = nullptr;
  ctl_pfnPowerTelemetryGet_t telemetry_ = nullptr;
  ctl_pfnEnumFrequencyDomains_t enum_freq_ = nullptr;
  ctl_pfnFrequencyGetProperties_t freq_props_ = nullptr;
  ctl_pfnFrequencyGetState_t freq_state_ = nullptr;
  ctl_pfnEnumEngineGroups_t enum_engines_ = nullptr;
  ctl_pfnEngineGetProperties_t engine_props_ = nullptr;
  ctl_pfnEngineGetActivity_t engine_activity_ = nullptr;
  ctl_pfnEnumTemperatureSensors_t enum_temps_ = nullptr;
  ctl_pfnEnumPowerDomains_t enum_power_ = nullptr;
  ctl_api_handle_t api_ = nullptr;
  ctl_device_adapter_handle_t dev_ = nullptr;
  bool dev_matched_ = false;
  ctl_freq_handle_t freq_gpu_ = nullptr, freq_media_ = nullptr;
  ctl_engine_handle_t engines_[3] = {};  // indexed by ctl_engine_group_t GT / RENDER / MEDIA
};

// Channel blocks read_freq / read_engine fill must stay contiguous in kChannels.
static_assert(ch("gpu_freq_tdp_mhz") == ch("gpu_freq_request_mhz") + 1);
static_assert(ch("gpu_freq_efficient_mhz") == ch("gpu_freq_request_mhz") + 2);
static_assert(ch("gpu_freq_actual_mhz") == ch("gpu_freq_request_mhz") + 3);
static_assert(ch("gpu_freq_throttle_reasons") == ch("gpu_freq_request_mhz") + 4);
static_assert(ch("media_freq_throttle_reasons") == ch("media_freq_request_mhz") + 4);
static_assert(ch("media_freq_actual_mhz") == ch("media_freq_request_mhz") + 3);
static_assert(ch("engine_gt_timestamp_us") == ch("engine_gt_active_us") + 1);
static_assert(ch("engine_render_timestamp_us") == ch("engine_render_active_us") + 1);
static_assert(ch("engine_media_timestamp_us") == ch("engine_media_active_us") + 1);
static_assert(CTL_ENGINE_GROUP_GT == 0 && CTL_ENGINE_GROUP_RENDER == 1 && CTL_ENGINE_GROUP_MEDIA == 2);

#else  // !VI_TELEMETRY_HAVE_IGCL

class IgclSource final : public Source {
 public:
  explicit IgclSource(std::optional<Luid>) {}
  SourceKind kind() const override { return SourceKind::Igcl; }
  SourceInfo open() override {
    SourceInfo info;
    info.kind = SourceKind::Igcl;
    info.reason = "built without igcl_api.h (VI_TELEMETRY_HAVE_IGCL=0)";
    return info;
  }
  bool sample(RawSample&) override { return false; }
  void close() override {}
};

#endif

}  // namespace

std::unique_ptr<Source> make_igcl_source(std::optional<Luid> adapter) {
  return std::make_unique<IgclSource>(adapter);
}

}  // namespace vi::telemetry
