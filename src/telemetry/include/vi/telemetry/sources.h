#pragma once
// Individual telemetry sources and their pure parsing / decoding helpers. Sampler (telemetry.h) is the normal
// entry point; this header exists so every parser and every source can be tested on its own.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vi/telemetry/telemetry.h"

namespace vi::telemetry {

// A source is opened, sampled and closed on ONE thread (the sampler gives each periodic source its own).
class Source {
 public:
  virtual ~Source() = default;
  virtual SourceKind kind() const = 0;
  // Probes and opens the source. The result's channels are fixed for the whole session.
  virtual SourceInfo open() = 0;
  // Appends nothing and returns false when this sample failed (the session continues).
  virtual bool sample(RawSample& out) = 0;
  // Releases every handle / query / context. Idempotent; also called by the destructor.
  virtual void close() = 0;
};

std::unique_ptr<Source> make_emi_source();
std::unique_ptr<Source> make_igcl_source(std::optional<Luid> adapter);
// `target_pid` (0 = none) is read at every sample, so the sampler can retarget without reopening the query.
std::unique_ptr<Source> make_pdh_source(std::optional<Luid> adapter, const std::atomic<uint32_t>* target_pid);
std::unique_ptr<Source> make_battery_source();

// ---- EMI (Windows SDK emi.h; docs: learn.microsoft.com/windows-hardware/drivers/powermeter/energy-meter-interface)
namespace emi {

inline constexpr const char* kRaplPkg = "RAPL_Package0_PKG";
inline constexpr const char* kRaplPp0 = "RAPL_Package0_PP0";
inline constexpr const char* kRaplPp1 = "RAPL_Package0_PP1";
inline constexpr const char* kRaplDram = "RAPL_Package0_DRAM";
// Per device channel <name>: "<name>.energy_pwh" (AbsoluteEnergy minus the session base, picowatt-hours) and
// "<name>.time_100ns" (AbsoluteTime, 100 ns units).
inline constexpr const char* kEnergySuffix = ".energy_pwh";
inline constexpr const char* kTimeSuffix = ".time_100ns";

struct ChannelMeta {
  std::string name;   // UTF-8
  uint32_t unit = 0;  // EMI_MEASUREMENT_UNIT (0 = EmiMeasurementUnitPicowattHours)
};

struct Metadata {
  std::string oem, model;  // HardwareOEM / HardwareModel (UTF-8)
  uint16_t revision = 0;
  std::vector<ChannelMeta> channels;
};

struct Reading {
  uint64_t energy_pwh = 0;  // AbsoluteEnergy
  uint64_t time_100ns = 0;  // AbsoluteTime
};

// EMI_METADATA_V2 as returned by IOCTL_EMI_GET_METADATA. Every field is bounds-checked against `buf` (channels
// are walked with the EMI_CHANNEL_V2_NEXT_CHANNEL rule: next = channel + offsetof(ChannelName) + ChannelNameSize).
// A truncated or inconsistent buffer is an error; nothing outside `buf` is ever read.
std::expected<Metadata, std::string> parse_metadata_v2(std::span<const std::byte> buf);
// EMI_MEASUREMENT_DATA_V2 for `channel_count` channels (IOCTL_EMI_GET_MEASUREMENT).
std::expected<std::vector<Reading>, std::string> parse_measurement_v2(std::span<const std::byte> buf,
                                                                      size_t channel_count);
// W = dE[pWh] x 3.6e-9 J/pWh / (dT[100 ns] x 1e-7 s); NaN when dT == 0.
double watts(double d_energy_pwh, double d_time_100ns);
inline constexpr double kJoulesPerPwh = 3.6e-9;
inline constexpr double kSecondsPer100ns = 1e-7;

}  // namespace emi

// ---- IGCL (igcl_api.h of the promoted PresentMon v2.6.1; the header is optional at build time) ----------------
namespace igcl {

// True when the build found igcl_api.h (VI_TELEMETRY_HAVE_IGCL=1).
bool compiled_in();

// Fixed channel list of the IGCL source (values: doubles; flags 1 = true, 0 = false_or_unsupported; NaN = n/a, or the
// item is unsupported / not a double / not in the unit the channel name states).
inline constexpr const char* kChannels[] = {
    // ctl_power_telemetry_t.timeStamp, seconds, >= 1 ms accuracy. igcl_api.h:6480 documents "since Jan 1, 1970 UTC",
    // but ControlLib 1.2.291.0 returned ~6.8e5 s here, matching the EMI AbsoluteTime uptime clock (vi_telemetry_probe
    // --out, 2026-12-10): only differences are ever used, never the absolute value.
    "timestamp_s",
    "gpu_energy_j",              // gpuEnergyCounter (monotonic J)
    "gpu_clock_mhz",             // gpuCurrentClockFrequency
    "global_activity_s",         // globalActivityCounter (monotonic busy s)
    "render_compute_activity_s", // renderComputeActivityCounter
    "media_activity_s",          // mediaActivityCounter
    "gpu_power_limited",         // plain bool, no support bit (igcl_api.h:6508 in v2.6.1)
    "gpu_temperature_limited",   // :6512
    "gpu_current_limited",       // :6517
    "gpu_voltage_limited",       // :6520
    "gpu_utilization_limited",   // :6524
    "gpu_freq_request_mhz", "gpu_freq_tdp_mhz", "gpu_freq_efficient_mhz", "gpu_freq_actual_mhz",
    "gpu_freq_throttle_reasons",  // ctlFrequencyGetState, CTL_FREQ_DOMAIN_GPU (negative MHz = unknown)
    "media_freq_request_mhz", "media_freq_tdp_mhz", "media_freq_efficient_mhz", "media_freq_actual_mhz",
    "media_freq_throttle_reasons",  // CTL_FREQ_DOMAIN_MEDIA
    "engine_gt_active_us", "engine_gt_timestamp_us",  // ctlEngineGetActivity (monotonic us)
    "engine_render_active_us", "engine_render_timestamp_us",
    "engine_media_active_us", "engine_media_timestamp_us",
};
inline constexpr size_t kChannelCount = sizeof(kChannels) / sizeof(kChannels[0]);
// Index of a channel name in kChannels (asserted at compile time by igcl.cpp / summarize.cpp users).
constexpr size_t channel_index(std::string_view name) {
  for (size_t i = 0; i < kChannelCount; ++i)
    if (name == kChannels[i]) return i;
  return kChannelCount;
}

// ctl_freq_throttle_reason_flag_t bits (igcl_api.h:5416-5428 in v2.6.1); igcl.cpp static_asserts them against the
// header when it is available.
inline constexpr uint32_t kThrottleAvgPowerCap = 1u << 0;    // PL1
inline constexpr uint32_t kThrottleBurstPowerCap = 1u << 1;  // PL2
inline constexpr uint32_t kThrottleCurrentLimit = 1u << 2;   // PL4
inline constexpr uint32_t kThrottleThermalLimit = 1u << 3;
inline constexpr uint32_t kThrottlePsuAlert = 1u << 4;
inline constexpr uint32_t kThrottleSwRange = 1u << 5;
inline constexpr uint32_t kThrottleHwRange = 1u << 6;

enum class LimitKind : uint8_t { Power, Temperature, Current, Voltage, Utilization };

// The five ctl_power_telemetry_t gpu*Limited fields are plain bools WITHOUT a bSupported bit: a false can mean
// "not limited" or "not implemented". They are therefore recorded as true / false_or_unsupported, and a verdict
// needs corroboration from ctlFrequencyGetState of the GPU domain:
//   True                flag true AND (matching throttleReasons bit, or tdp < request for Power/Temperature)
//   TrueUncorroborated  flag true, nothing confirms it
//   False               flag false AND the frequency state is known and shows neither the matching reason bit nor
//                       (Power/Temperature) tdp < request
//   FalseOrUnsupported  flag false (or not sampled) and nothing confirms it; Voltage / Utilization have no
//                       matching reason bit, so a false flag of theirs is always FalseOrUnsupported
enum class LimitVerdict : uint8_t { False, FalseOrUnsupported, True, TrueUncorroborated };
const char* to_string(LimitVerdict v);  // "false", "false_or_unsupported", "true", "true_uncorroborated"

struct FreqState {
  double request_mhz = kNaN;      // negative or NaN = unknown
  double tdp_mhz = kNaN;
  double actual_mhz = kNaN;
  double throttle_reasons = kNaN;  // NaN = ctlFrequencyGetState not available / failed
};

LimitVerdict limit_verdict(LimitKind kind, double raw_flag, const FreqState& gpu);

// ControlLib file versions (VS_FIXEDFILEINFO). The mixed-runtime guard mirrors PresentMon v2.6.1
// IgclControlLibCompatibility.cpp (MIT): ctlInit is refused when present display adapters carry both a
// pre-hotfix runtime (< 1.2.269.269) and a zesInit-only runtime (>= 1.3).
struct FileVersion {
  uint16_t major = 0, minor = 0, build = 0, priv = 0;
};
bool is_pre_hotfix(FileVersion v);
bool is_zes_init_only(FileVersion v);
bool versions_mismatched(std::span<const FileVersion> versions);
std::string to_string(const FileVersion& v);

}  // namespace igcl

// ---- PDH (instance-name parsers and aggregation; counter set names verified with typeperf on build 26340) -------
namespace pdh {

// "pid_<P>_luid_0x<H>_0x<L>_phys_<n>_eng_<n>_engtype_<T>" (T may be empty)
struct GpuEngineInstance {
  uint32_t pid = 0;
  Luid luid;
  uint32_t phys = 0;
  uint32_t eng = 0;
  std::string engtype;
};
std::optional<GpuEngineInstance> parse_gpu_engine_instance(std::string_view name);

// "pid_<P>_luid_0x<H>_0x<L>_phys_<n>"   (GPU Process Memory)
struct GpuProcessMemoryInstance {
  uint32_t pid = 0;
  Luid luid;
  uint32_t phys = 0;
};
std::optional<GpuProcessMemoryInstance> parse_gpu_process_memory_instance(std::string_view name);

// "luid_0x<H>_0x<L>_phys_<n>"   (GPU Adapter Memory)
struct GpuAdapterMemoryInstance {
  Luid luid;
  uint32_t phys = 0;
};
std::optional<GpuAdapterMemoryInstance> parse_gpu_adapter_memory_instance(std::string_view name);

// "<group>,<number>"   (Processor Information; "_Total" and "<g>,_Total" are rejected)
struct ProcessorInstance {
  uint16_t group = 0;
  uint8_t number = 0;
};
std::optional<ProcessorInstance> parse_processor_instance(std::string_view name);

struct EngineUtil {
  GpuEngineInstance inst;
  double pct = 0;
};

// Task Manager convention (devblogs.microsoft.com/directx/gpus-in-the-task-manager): an engine's utilisation is
// the sum over processes of that engine (luid, phys, eng); the GPU's utilisation is that of the busiest engine.
// Only instances of `adapter` count. Non-finite or negative inputs are ignored. NaN fields: nothing matched.
struct GpuUtilAggregate {
  double busiest_pct = kNaN;
  double busiest_3d_pct = kNaN;         // engines whose engtype is exactly "3D"
  double target_busiest_pct = kNaN;     // target pid only
  double target_3d_pct = kNaN;
  size_t engines = 0;                   // distinct engines of the adapter
};
GpuUtilAggregate aggregate_gpu_engines(std::span<const EngineUtil> items, Luid adapter,
                                       std::optional<uint32_t> target_pid);

// Channel names of the PDH source.
inline constexpr const char* kCpuPrefix = "cpu.";  // "cpu.<g>,<n>.<field>"
inline constexpr const char* kCpuFields[] = {"freq_mhz", "perf_pct", "utility_pct", "perf_limit_pct",
                                             "perf_limit_flags", "parking"};
inline constexpr const char* kGpuBusiestPct = "gpu.busiest_engine_pct";
inline constexpr const char* kGpu3dPct = "gpu.3d_pct";
inline constexpr const char* kTargetPid = "target.pid";
inline constexpr const char* kTargetBusiestPct = "target.busiest_engine_pct";
inline constexpr const char* kTarget3dPct = "target.3d_pct";
inline constexpr const char* kTargetSharedBytes = "target.shared_bytes";
inline constexpr const char* kTargetLocalBytes = "target.local_bytes";
inline constexpr const char* kAdapterSharedBytes = "adapter.shared_bytes";
inline constexpr const char* kThermalMinPassiveLimitPct = "thermal.min_passive_limit_pct";
inline constexpr const char* kThermalThrottleReasons = "thermal.throttle_reasons";  // OR over zones
inline constexpr const char* kThermalZones = "thermal.zones";

}  // namespace pdh

// ---- battery ------------------------------------------------------------------------------------------------------
namespace battery {

inline constexpr const char* kChannels[] = {
    "ac_online",          // GetSystemPowerStatus ACLineStatus (1/0; NaN = 255 unknown)
    "battery_percent",    // BatteryLifePercent (NaN = 255 unknown)
    "battery_saver_on",   // SystemStatusFlag bit 0
    "battery_present",    // SYSTEM_BATTERY_STATE.BatteryPresent
    "charging",           // .Charging
    "discharging",        // .Discharging
    "max_capacity_mwh",   // .MaxCapacity
    "remaining_capacity_mwh",  // .RemainingCapacity
    "rate_mw",            // .Rate decoded as a signed LONG (decode_rate_mw)
};
inline constexpr size_t kChannelCount = sizeof(kChannels) / sizeof(kChannels[0]);

// SYSTEM_BATTERY_STATE.Rate is declared DWORD but "should be treated as a LONG as it can contain negative values"
// (positive = charging, negative = discharging, mW; learn.microsoft.com/windows/win32/api/winnt/
// ns-winnt-system_battery_state). BATTERY_UNKNOWN_RATE (0x80000000, poclass.h:429) decodes to NaN.
double decode_rate_mw(uint32_t raw);
// Whole-system power drawn from the battery: -rate_mw / 1000 when discharging (rate < 0), else NaN.
double discharge_watts(double rate_mw);

}  // namespace battery

}  // namespace vi::telemetry
