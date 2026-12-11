#pragma once
// Every external effect of vi_tune sits behind one of these interfaces (docs/PHASE1_DESIGN.md "tune_core"):
//   IFileSystem       settings files, backups, run directories      (real: vi::fs::read_file / atomic_write)
//   IClock            QPC + sleeping + wall clock                    (real: vi::qpc_now / Sleep / GetSystemTime)
//   IProcessLauncher  launch, wait for a process, wait for exit      (real: vi::procctl launch_direct / launch_uri)
//   IElevationProbe   TokenElevation                                 (real: vi::procctl::token_is_elevated)
//   ICapture(Factory) frame records of one run                       (real: vi::capture ETW, or frames_inproc.csv)
//   ITelemetry        power / clock sampler + environment            (real: vi::telemetry::Sampler)
//   IProcCtl          process knobs, foreground, shaping, power mode (real: vi::procctl)
//   IOwnerPrompt      the owner presses Play / quits the game        (real: console prompt, owned by the CLI)
// Tests inject fakes for all of them: no test launches a game, touches a real settings file, changes a process or the
// power mode, or starts ETW.
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "vi/capture/capture.h"
#include "vi/core/json.h"
#include "vi/procctl/launch.h"
#include "vi/procctl/power_mode.h"
#include "vi/procctl/procctl.h"
#include "vi/procctl/shaper.h"
#include "vi/telemetry/telemetry.h"

namespace vi {
class UndoJournal;
}

namespace vi::tune {

// ---- file system ------------------------------------------------------------------------------------------------
struct FileEntry {
  std::filesystem::path path;
  uint64_t size = 0;
};

class IFileSystem {
 public:
  virtual ~IFileSystem() = default;
  virtual std::expected<std::string, std::string> read(const std::filesystem::path& path) = 0;
  // Crash-safe replacement (the real implementation is vi::fs::atomic_write). The parent directory must exist.
  virtual std::expected<void, std::string> write_atomic(const std::filesystem::path& path, std::string_view bytes) = 0;
  virtual std::expected<void, std::string> remove(const std::filesystem::path& path) = 0;
  virtual bool exists(const std::filesystem::path& path) = 0;
  virtual std::expected<void, std::string> create_directories(const std::filesystem::path& path) = 0;
  // Regular files under `root` (depth-limited, at most max_files; links are not followed). Sorted by path.
  virtual std::expected<std::vector<FileEntry>, std::string> list_files(const std::filesystem::path& root,
                                                                        size_t max_depth, size_t max_files) = 0;
  // vi::fs::is_under_onedrive heuristic.
  virtual bool is_under_onedrive(const std::filesystem::path& path) = 0;
};
std::shared_ptr<IFileSystem> real_file_system();

// ---- clock ------------------------------------------------------------------------------------------------------
class IClock {
 public:
  virtual ~IClock() = default;
  virtual int64_t qpc_now() = 0;
  virtual int64_t qpc_frequency() = 0;
  virtual void sleep_ms(uint32_t ms) = 0;
  virtual uint64_t unix_ms() = 0;
};
std::shared_ptr<IClock> real_clock();

// ---- elevation --------------------------------------------------------------------------------------------------
class IElevationProbe {
 public:
  virtual ~IElevationProbe() = default;
  // Fail closed: an error is treated as "elevated" by every caller.
  virtual std::expected<bool, std::string> is_elevated() = 0;
};
std::shared_ptr<IElevationProbe> real_elevation_probe();

// ---- process launch ---------------------------------------------------------------------------------------------
struct LaunchedProcess {
  procctl::ProcessIdentity identity;
  uint64_t token = 0;           // launcher-private handle id (0: not launched by this launcher, e.g. found by name)
  bool anti_cheat = false;      // watch by Toolhelp polling, never hold a handle
  procctl::KnobResult pre_resume_knobs;  // launch_direct only
};

enum class ExitWait : uint8_t { Exited, TimedOut, Error };

class IProcessLauncher {
 public:
  virtual ~IProcessLauncher() = default;
  // procctl::launch_direct (refuses kernel anti-cheat titles and elevated tokens).
  virtual std::expected<LaunchedProcess, procctl::Error> launch_direct(const std::filesystem::path& exe,
                                                                       const std::wstring& args,
                                                                       const std::filesystem::path& cwd,
                                                                       const procctl::KnobRequest& pre_resume,
                                                                       const procctl::LaunchPolicy& policy) = 0;
  // procctl::launch_uri (never obtains a process handle).
  virtual std::expected<void, procctl::Error> launch_uri(const std::wstring& uri,
                                                         const procctl::LaunchPolicy& policy) = 0;
  // procctl::wait_for_process over Toolhelp (no handle) for any of `image_names`.
  virtual std::expected<LaunchedProcess, procctl::Error> wait_for_process(const std::vector<std::wstring>& image_names,
                                                                          std::chrono::milliseconds timeout,
                                                                          bool anti_cheat) = 0;
  // Waits up to `timeout` for the process to exit (anti-cheat targets: Toolhelp polling, no handle held).
  virtual ExitWait wait_exit(const LaunchedProcess& p, std::chrono::milliseconds timeout) = 0;
  // Exit code of a process this launcher created (nullopt: still running, unknown or not ours).
  virtual std::optional<uint32_t> exit_code(const LaunchedProcess& p) = 0;
  // WM_CLOSE to the process's top-level windows (procctl::request_close). Never terminates.
  virtual std::expected<uint32_t, procctl::Error> request_close(const LaunchedProcess& p) = 0;
  // Releases launcher resources (closes the job of a direct child: a still-running child is terminated with it).
  virtual void release(LaunchedProcess& p) = 0;
  // Runs `exe args` (direct launch, no window, same elevation rules) and returns its stdout once it exits.
  virtual std::expected<std::string, std::string> run_for_stdout(const std::filesystem::path& exe,
                                                                 const std::wstring& args,
                                                                 std::chrono::milliseconds timeout) = 0;
};
std::shared_ptr<IProcessLauncher> real_process_launcher();

// ---- process control --------------------------------------------------------------------------------------------
struct ProcessEntry {  // Toolhelp only: no handle was opened to produce it
  uint32_t pid = 0;
  uint32_t parent_pid = 0;
  std::wstring image_name;
};

struct ProcessDetails {
  procctl::ProcessIdentity identity;  // image_path when readable through a T1 handle
  std::string file_version;           // VS_FIXEDFILEINFO "a.b.c.d" of image_path ("" when unavailable)
};

class IProcCtl {
 public:
  virtual ~IProcCtl() = default;
  virtual std::vector<ProcessEntry> snapshot() = 0;  // Toolhelp only
  virtual std::optional<uint32_t> foreground_pid() = 0;
  virtual std::expected<ProcessDetails, procctl::Error> details(uint32_t pid) = 0;  // short-lived T1 handle
  virtual procctl::KnobResult apply(const procctl::ProcessIdentity& id, const procctl::KnobRequest& request,
                                    const procctl::ApplyPolicy& policy) = 0;
  virtual std::expected<void, procctl::Error> restore(const procctl::KnobResult& result, UndoJournal& journal) = 0;
  // Background shaping (opt-in): plan has no side effects; apply / restore are journaled.
  virtual procctl::ShapePlan shape_plan(const procctl::ProcessIdentity& target, const procctl::ShaperConfig& cfg) = 0;
  virtual std::vector<procctl::ShapeApplied> shape_apply(const procctl::ShapePlan& plan) = 0;
  virtual std::vector<procctl::ShapeRestored> shape_restore() = 0;
  // User power mode (opt-in): describe is a dry run; apply / restore are journaled.
  virtual std::string power_describe(const procctl::PowerModeRequest& request) = 0;
  virtual std::expected<void, procctl::Error> power_apply(const procctl::PowerModeRequest& request) = 0;
  virtual std::expected<void, procctl::Error> power_restore() = 0;
};
// The real backend; shaping and power-mode changes are journaled in `journal`.
std::shared_ptr<IProcCtl> real_proc_ctl(UndoJournal& journal);

// ---- capture ----------------------------------------------------------------------------------------------------
enum class CaptureMode : uint8_t { Etw, Inproc, None };
const char* to_string(CaptureMode m);  // "etw", "inproc", "none"
std::optional<CaptureMode> capture_mode_from_string(std::string_view s);

struct CollectedFrames {
  std::vector<capture::FrameRecord> records;
  double vblank_ms = std::numeric_limits<double>::quiet_NaN();  // in-process: DXGI SyncQPCTime deltas; ETW: NaN
  size_t inproc_rows = 0;                                        // in-process: measured rows of frames_inproc.csv
};

class ICapture {
 public:
  virtual ~ICapture() = default;
  virtual CaptureMode mode() const = 0;
  virtual std::expected<void, std::string> start(const std::vector<uint32_t>& pids) = 0;
  virtual void add_target_pid(uint32_t pid) = 0;
  virtual void stop(std::optional<int64_t> drain_until_qpc) = 0;
  // Every record of the run. In-process capture reads <run_dir>/frames_inproc.csv written by the stand-in.
  virtual std::expected<CollectedFrames, std::string> collect(const std::filesystem::path& run_dir) = 0;
  virtual capture::Health health() const = 0;
};

struct CaptureAvailability {
  bool available = false;
  std::string reason;        // why not (e.g. Performance Log Users missing)
  std::string owner_action;  // what the owner can do about it
};

// Owner action for a build without the PresentMon subset (ETW capture availability and `vi_tune doctor`). PresentMon is
// a promoted source tree, not a tools/fetch_deps.py download (RUNBOOK.md section 1.1); CMake configure verifies the
// staged subset against config/pm_subset.lock.json (src/capture/cmake/ViPresentData.cmake).
inline constexpr std::string_view kPresentMonOwnerAction =
    "if third_party/GameTechDev__PresentMon is missing, clone PresentMon's pinned tag into "
    "third_party/_quarantine, then run security/audit_repo.py audit --defender and promote (RUNBOOK.md section 1.1); "
    "then re-run CMake configure (it checks the subset against config/pm_subset.lock.json) and rebuild";

class ICaptureFactory {
 public:
  virtual ~ICaptureFactory() = default;
  virtual CaptureAvailability availability(CaptureMode mode) = 0;
  virtual std::unique_ptr<ICapture> create(CaptureMode mode) = 0;
  // Stops stale VI-Capture-<pid> sessions of dead processes; returns how many were stopped (preflight).
  virtual uint32_t stop_stale_sessions() = 0;
  virtual std::string presentmon_commit() = 0;
};
std::shared_ptr<ICaptureFactory> real_capture_factory();

// ---- telemetry --------------------------------------------------------------------------------------------------
// The environment fields the validity gates compare between sweep start and every run, plus the full fingerprint.
struct EnvironmentInfo {
  std::optional<bool> hags_enabled;
  std::string umd_version;  // graphics driver
  uint32_t refresh_hz = 0;  // primary display mode (never DWM timing)
  std::optional<bool> ac_online;
  std::string power_mode;   // effective power mode name
  bool wsl_vm_running = false;
  std::optional<double> defender_cpu_s;
  std::optional<bool> documents_on_onedrive;
  std::string os_build;     // "major.minor.build.ubr"
  json::Value fingerprint;  // vi::telemetry::EnvironmentFingerprint::to_json (no user paths)
};
json::Value to_json(const EnvironmentInfo& e);
// sha256 of the gate-relevant fields (hags, driver, refresh, os build): equal hashes = same environment.
std::string environment_hash(const EnvironmentInfo& e);

class ITelemetry {
 public:
  virtual ~ITelemetry() = default;
  // Starts a fresh sampler (one per run; started before the benchmark window, stopped after it).
  virtual std::expected<std::vector<telemetry::SourceInfo>, std::string> start() = 0;
  virtual void set_target_pid(std::optional<uint32_t> pid) = 0;
  virtual void stop() = 0;
  virtual telemetry::TelemetryLog log() const = 0;
  // telemetry::summarize over the current log on the system topology.
  virtual telemetry::WindowSummary summarize(int64_t qpc_begin, int64_t qpc_end) const = 0;
  virtual EnvironmentInfo environment() = 0;
  // Mean package power over the next `seconds` (EMI only; NaN when unavailable). Used for the idle baseline and the
  // cooldown between runs.
  virtual double measure_pkg_w(double seconds) = 0;
  // CPU seconds of every process except `exclude_pids` (and anti-cheat images) between the two calls
  // (vi::telemetry::ForeignCpuSampler; no handle to an excluded process is ever opened).
  virtual void foreign_cpu_begin(const std::vector<uint32_t>& exclude_pids) = 0;
  virtual std::optional<double> foreign_cpu_end() = 0;
};
std::shared_ptr<ITelemetry> real_telemetry();

// ---- owner prompt -----------------------------------------------------------------------------------------------
class IOwnerPrompt {
 public:
  virtual ~IOwnerPrompt() = default;
  // Shows `message` and waits for the owner. false = the owner declined / cancelled.
  virtual bool confirm(std::string_view message) = 0;
  virtual void info(std::string_view message) = 0;
};

// ---- calibration ------------------------------------------------------------------------------------------------
// The thermal covariate (design (f) step 5): vi::runtime::run_int_add_chain on a performance-class thread. The default
// runs 1e9 dependent adds (15,625,000 iterations of the kernel's 64-add body, cpu_bench.h); run_int_add_chain(1e9)
// taken literally would be 6.4e10 dependent adds, about 13 s per run on a ~4.8 GHz P-core (unverified clock).
struct CalibrationSample {
  double ns = 0;  // wall time of the kernel
  bool verified = false;
  int64_t qpc_begin = 0, qpc_end = 0;
};
using CalibrationFn = std::function<CalibrationSample()>;
CalibrationFn real_calibration(uint64_t iterations = 15'625'000ull);

}  // namespace vi::tune
