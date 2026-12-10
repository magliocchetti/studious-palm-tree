#pragma once
// Read-only, unelevated environment fingerprint recorded with every run (HAGS, driver, OS build, power source,
// display mode, background-noise heuristics) and a foreign-CPU-time sampler for the measurement window.
// Nothing in this header changes any system or process state.
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/telemetry/telemetry.h"

namespace vi::telemetry {

// Hardware-accelerated GPU scheduling: D3DKMTOpenAdapterFromLuid (d3dkmthk.h:6356) + D3DKMTQueryAdapterInfo
// (:6292) with KMTQAITYPE_WDDM_2_7_CAPS = 70 (:2692) -> D3DKMT_WDDM_2_7_CAPS (d3dkmdt.h:2130-2142), then
// D3DKMTCloseAdapter. Either the bools are set, or `ntstatus` / `stage` record which call failed.
struct HagsState {
  std::optional<bool> supported;           // HwSchSupported
  std::optional<bool> enabled;             // HwSchEnabled
  std::optional<bool> enabled_by_default;  // HwSchEnabledByDefault
  int32_t ntstatus = 0;                    // NTSTATUS of the failing call (0 = success)
  std::string stage;                       // "open", "query" or "" (success)
};
HagsState query_hags(const Luid& adapter);

struct DisplayMode {
  std::string device;  // GDI device name, e.g. "\\.\DISPLAY1"
  bool primary = false;
  uint32_t width = 0, height = 0, bits_per_pixel = 0;
  uint32_t refresh_hz = 0;  // DEVMODEW.dmDisplayFrequency (ENUM_CURRENT_SETTINGS)
};
// Every display attached to the desktop (EnumDisplayDevicesW + EnumDisplaySettingsW(ENUM_CURRENT_SETTINGS)).
// NEVER DwmGetCompositionTimingInfo: config/hardware_profile.json:2358-2361 shows a 60 Hz mode but 100 Hz DWM
// timing on this machine.
std::vector<DisplayMode> query_display_modes();

struct OsBuild {
  uint32_t major = 0, minor = 0, build = 0;
  std::optional<uint32_t> ubr;  // HKLM\...\Windows NT\CurrentVersion\UBR (registry, read-only)
  std::string source;           // "RtlGetVersion" or "registry" (CurrentBuildNumber fallback)
};
OsBuild query_os_build();

struct EnvironmentOptions {
  bool measure_defender = true;
  uint32_t defender_window_ms = 2000;  // MsMpEng.exe CPU-time delta window
};

struct EnvironmentFingerprint {
  Luid adapter_luid;
  std::string adapter_description;
  std::string umd_version;  // IDXGIAdapter::CheckInterfaceSupport(__uuidof(IDXGIDevice)), "a.b.c.d"
  HagsState hags;
  OsBuild os;
  std::optional<bool> ac_online;
  std::optional<bool> battery_present, battery_charging, battery_saver_on;
  std::optional<uint32_t> battery_percent;
  std::vector<DisplayMode> displays;
  // HEURISTIC (vi::fs::is_under_onedrive): the Documents known folder lies under the OneDrive root that the OneDrive
  // client exports through its environment variables (game settings files may then sync mid-run). nullopt: the
  // Documents folder could not be resolved. Only the verdict is recorded, never the path.
  std::optional<bool> documents_on_onedrive_heuristic;
  // HEURISTIC: image names vmmem / vmmemWSL (WSL 2 utility VM) running anywhere on the system. The names are
  // UNVERIFIED (design): not documented by Microsoft, only observed on this machine in the Toolhelp process list
  // (test_telemetry_environment output, 2026-12-09).
  bool wsl_vm_running_heuristic = false;
  std::vector<std::string> wsl_images_seen;
  // MsMpEng.exe user+kernel CPU seconds consumed during the window (nullopt: not running / unreadable). It is a
  // protected process, so unelevated the handle query is denied and the PDH Process counter is used instead.
  std::optional<double> defender_cpu_s;
  uint32_t defender_window_ms = 0;
  std::string defender_source;  // "GetProcessTimes" or the PDH counter path
  std::string defender_error;

  json::Value to_json() const;
};

EnvironmentFingerprint query_environment(const Luid& adapter, const EnvironmentOptions& opt = {});

// CPU seconds consumed by every process EXCEPT an exclusion set, between begin() and end(). Excluded images are
// matched (case-insensitively, by prefix) from the Toolhelp snapshot BEFORE any handle is opened, so anti-cheat
// processes are never opened at all. Others are opened with PROCESS_QUERY_LIMITED_INFORMATION only
// (GetProcessTimes); processes that deny access are counted as unknown, never guessed. Processes are keyed by
// (pid, creation time), so a reused PID is never mistaken for the original process.
class ForeignCpuSampler {
 public:
  struct Options {
    std::vector<uint32_t> exclude_pids;  // the target (and anything else the caller wants left out)
    // Anti-cheat images from the design's exclusion list (docs/PHASE1_DESIGN.md, procctl BackgroundShaper).
    std::vector<std::string> exclude_image_prefixes = {"BEService", "EasyAntiCheat", "start_protected_game.exe"};
  };
  struct Result {
    double foreign_cpu_s = 0;      // sum over measured processes
    uint32_t measured = 0;         // processes with a CPU-time delta
    uint32_t denied = 0;           // OpenProcess / GetProcessTimes refused: unknown
    uint32_t started_during = 0;   // created after begin(): their whole CPU time counts
    uint32_t exited_during = 0;    // gone at end(): their last interval is unknown
    uint32_t excluded = 0;
    json::Value to_json() const;
  };

  ForeignCpuSampler();
  explicit ForeignCpuSampler(Options opt);
  void begin();
  Result end();

 private:
  struct Entry {
    uint32_t pid = 0;
    uint64_t create_time = 0;  // FILETIME
    double cpu_s = 0;
  };
  Options opt_;
  std::vector<Entry> begin_;
  uint32_t begin_denied_ = 0;
  uint64_t begin_time_ = 0;  // FILETIME taken just before the begin() snapshot
  bool begun_ = false;
};

}  // namespace vi::telemetry
