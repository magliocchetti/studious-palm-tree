#pragma once
// vi_telemetry: unelevated power / clock / utilisation sampler for vi_tune.
//
// Every source runs on its own thread, stores QueryPerformanceCounter at call time, the source's OWN timestamp,
// and RAW cumulative counters or gauges (never only rates). summarize() then integrates energy and busy time
// exactly over any [qpc_begin, qpc_end) window on the same QPC timebase PresentMon uses, interpolating the
// cumulative counters linearly at the window edges.
//
// Sources (all verified unelevated on the target machine, docs/research/2026-12-09_phase1_research.json):
//   Emi       Energy Meter Interface (RAPL_Package0_{PKG,PP0,PP1,DRAM}, picowatt-hours), 100 Hz bench / 10 Hz monitor
//   Igcl      Intel Graphics Control Library: GPU energy, clock, activity counters, throttle flags, 20 Hz
//   Pdh       Performance counters: per-LP frequency / performance / limits, GPU engine utilisation, GPU memory
//   Battery   GetSystemPowerStatus + CallNtPowerInformation(SystemBatteryState), 1 Hz
//   PowerMode effective power mode (EFFECTIVE_POWER_MODE_V2) and AC/DC notifications, event driven
//
// TEMPERATURE is deliberately absent: IGCL reports 0 sensors, the ACPI zone reads 0 K, D3DKMT perf data is all
// zeros on this machine and MSR drivers (WinRing0) are banned. Throttle proxies only (IGCL limited flags +
// throttleReasons, tdp vs request, PDH % Performance Limit, thermal-zone % Passive Limit).
//
// Hardware note: the package shares one 17-37 W budget (Intel ARK; docs/KNOWLEDGE_INDEX.md §6.2 "Power") between the
// P-cores, the LP-E island and the Arc 140V, so the sampler itself costs package power. Its threads therefore run on
// the efficiency class with EcoQoS (they only wait on timers and make short system calls). That overhead is NOT
// measured here: it is unmeasured until the campaign's M3 run (EMI-only vs the full sampler, change in PKG W;
// docs/PHASE1_DESIGN.md "campaign").
#include <cmath>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"

namespace vi::runtime {
struct Topology;
}

namespace vi::telemetry {

inline constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

enum class SourceKind : uint8_t { Emi, Igcl, Pdh, Battery, PowerMode };
inline constexpr SourceKind kAllSourceKinds[] = {SourceKind::Emi, SourceKind::Igcl, SourceKind::Pdh,
                                                 SourceKind::Battery, SourceKind::PowerMode};
const char* to_string(SourceKind k);  // "emi", "igcl", "pdh", "battery", "power_mode"
std::optional<SourceKind> source_kind_from_string(std::string_view s);

// Adapter LUID without <windows.h> (LUID: LowPart DWORD, HighPart LONG).
struct Luid {
  uint32_t low = 0;
  int32_t high = 0;
  friend bool operator==(const Luid&, const Luid&) = default;
};
// "0x%08X_0x%08X" (HighPart, LowPart): the spelling PDH uses inside "luid_..." instance names.
std::string to_string(const Luid& l);

struct SourceInfo {
  SourceKind kind = SourceKind::Emi;
  bool available = false;
  std::string reason;                 // why the source is unavailable ("" when available)
  std::string version;                // driver / interface version + struct sizes (e.g. ControlLib file version)
  std::vector<std::string> channels;  // names of RawSample::values for this source, in order
  double hz = 0;                      // nominal sampling rate; 0 = event driven
  json::Value meta;                   // source-specific details (device, supported fields, bases, ...)
};

struct RawSample {
  int64_t qpc = 0;               // QPC midpoint of the source call that produced the counters
  double source_time_s = kNaN;   // the source's own clock in seconds (EMI AbsoluteTime, IGCL timeStamp, ...)
  SourceKind kind = SourceKind::Emi;
  std::vector<double> values;    // raw cumulative counters or gauges, indexed like SourceInfo::channels; NaN = n/a
};

enum class PowerEventKind : uint8_t { EffectiveMode, PowerSource };
const char* to_string(PowerEventKind k);  // "effective_mode", "power_source"

struct PowerEvent {
  int64_t qpc = 0;
  PowerEventKind kind = PowerEventKind::EffectiveMode;
  // EffectiveMode: EFFECTIVE_POWER_MODE value. PowerSource: GUID_ACDC_POWER_SOURCE value (0 AC, 1 DC, 2 short-term
  // DC). -1 = unknown (no previous value).
  int64_t old_value = -1;
  int64_t new_value = -1;
  // true for the value the OS reports immediately after registration (the state at start); such events are the
  // baseline, never a change, and never invalidate a window.
  bool initial = false;
  std::string description;
};

struct SamplerConfig {
  bool emi = true;
  double emi_hz = 100;  // bench mode; 10 in monitor mode
  bool igcl = true;
  double igcl_hz = 20;  // own thread: measured IGCL call latency p99 ~26 ms (research)
  bool pdh = true;
  double pdh_hz = 10;
  bool battery = true;
  double battery_hz = 1;
  bool power_mode = true;
  std::optional<uint32_t> target_pid;
  bool place_on_efficiency_class = true;
  // Adapter whose GPU engines / memory / IGCL device are sampled. Default: the first hardware adapter of
  // IDXGIFactory6::EnumAdapterByGpuPreference(HIGH_PERFORMANCE). A LUID is never hard-coded.
  std::optional<Luid> adapter_luid;
};

struct TelemetryLog {
  int64_t qpc_freq = 0;
  std::vector<SourceInfo> sources;
  std::vector<RawSample> samples;  // in acquisition order per source (not globally sorted)
  std::vector<PowerEvent> power_events;

  const SourceInfo* source(SourceKind k) const;

  // JSON Lines: a header line, one line per source, then one line per sample and per power event. Doubles are
  // written in shortest round-trip form; NaN / +-inf are written as null and read back as NaN.
  std::string to_jsonl() const;
  std::expected<void, std::string> write_jsonl(const std::filesystem::path& path) const;  // vi::fs::atomic_write
  static std::expected<TelemetryLog, std::string> parse_jsonl(std::string_view text);
  static std::expected<TelemetryLog, std::string> read_jsonl(const std::filesystem::path& path);
};

// Multi-threaded sampler: one thread per periodic source (EMI, IGCL, PDH, battery); power-mode changes arrive as
// OS callbacks. start() opens every enabled source ON its thread and returns once all of them reported; stop()
// joins every thread, closes every handle / PDH query / IGCL context and unregisters every notification.
class Sampler {
 public:
  explicit Sampler(SamplerConfig cfg = {});
  ~Sampler();  // stop()
  Sampler(const Sampler&) = delete;
  Sampler& operator=(const Sampler&) = delete;

  // One SourceInfo per SourceKind (kAllSourceKinds order); disabled sources report available=false. Opening is done
  // on the sources' own threads; sampling begins on all of them together once every source has reported.
  // Throws std::logic_error when already running.
  std::vector<SourceInfo> start();
  void set_target_pid(std::optional<uint32_t> pid);  // takes effect at the next PDH sample
  // Joins every sampler thread, closes every source and unregisters the power notifications; the log keeps what was
  // collected and each available periodic source's meta gains "sample_failures".
  void stop();
  bool running() const;
  // Thread-safe DEEP copy of everything collected so far (SourceInfo::meta included, so it never aliases the
  // sampler's own JSON containers).
  TelemetryLog snapshot() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Opens and immediately closes every enabled source on the calling thread (no sampling threads): what
// `vi_telemetry_probe --list-sources` prints.
std::vector<SourceInfo> probe_sources(const SamplerConfig& cfg = {});

// The default adapter (see SamplerConfig::adapter_luid); nullopt when DXGI enumerates no hardware adapter.
std::optional<Luid> default_adapter_luid(std::string* description = nullptr);

// ---- window summary ----------------------------------------------------------------------------------------------
struct EnergyStats {
  double energy_j = kNaN;  // exact: cumulative counter interpolated at both window edges
  double avg_w = kNaN;     // energy_j / source-clock duration of the window
  double p95_w = kNaN;     // nearest-rank p95 of the per-interval powers overlapping the window
};

struct ClockStats {
  double avg_mhz = kNaN, p5_mhz = kNaN, p95_mhz = kNaN;
  size_t samples = 0;
};

struct WindowSummary {
  int64_t qpc_begin = 0, qpc_end = 0;
  double seconds = 0;

  EnergyStats pkg, pp0, pp1, dram, igcl_gpu;

  // IGCL activity counters (busy seconds / source seconds); ctlEngineGetActivity is the fallback.
  double gpu_busy_pct = kNaN, render_busy_pct = kNaN, media_busy_pct = kNaN;
  ClockStats gpu_clock;  // gpuCurrentClockFrequency (fallback: ctlFrequencyGetState actual)
  double gpu_actual_mhz_avg = kNaN, gpu_tdp_mhz_avg = kNaN, gpu_request_mhz_avg = kNaN;
  // Fractions of IGCL samples in the window. A 'limited' verdict needs corroboration (igcl::limit_verdict).
  double power_limited_frac = kNaN, power_limited_uncorroborated_frac = kNaN;
  double thermal_limited_frac = kNaN;
  double tdp_below_request_frac = kNaN;

  std::map<std::string, double> cpu_effective_mhz;  // by vi::runtime core class name ("performance", ...)
  double min_perf_limit_pct = kNaN;                 // PDH % Performance Limit, min over LPs and samples
  double min_passive_limit_pct = kNaN;              // PDH thermal zone % Passive Limit, min
  double gpu_util_pct = kNaN;                       // PDH busiest engine of the adapter (Task Manager convention)
  double target_3d_util_pct = kNaN;                 // PDH busiest 3D engine of the target pid
  double target_shared_bytes_avg = kNaN, target_shared_bytes_max = kNaN;

  std::optional<bool> ac_online;
  double battery_w = kNaN;  // whole-system W on DC only (-Rate / 1000)
  uint32_t power_mode_changes = 0;

  bool valid = true;
  std::vector<std::string> invalid_reasons;
  std::vector<std::string> notes;  // e.g. gpu_energy_sources_disagree (RAPL PP1 vs IGCL, not cross-validated)

  json::Value to_json() const;
};

WindowSummary summarize(const TelemetryLog& log, int64_t qpc_begin, int64_t qpc_end, const runtime::Topology& topo);

// PKG energy of the window divided by the presented frames (NaN without PKG energy or frames).
double joules_per_frame(const WindowSummary& s, uint64_t presented_frames);

}  // namespace vi::telemetry
