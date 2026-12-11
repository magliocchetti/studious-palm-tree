#pragma once
// vi_capture — per-frame present timing from ETW, analysed by Intel's PresentMon "PresentData" library and its
// metrics calculator (MIT; a pinned, hash-verified subset of PresentMon v2.6.1 compiled from third_party/).
// docs/PHASE1_DESIGN.md "capture".
//
// Privileges:
//   * Offline replay of an .etl file needs none (PresentMon MainThread.cpp: "If we are processing an ETL file
//     we don't need elevated privilege").
//   * A live real-time session needs membership of "Performance Log Users" (S-1-5-32-559) or an elevated token
//     (Microsoft Learn, StartTraceW). Without it start() fails with ERROR_ACCESS_DENIED, reported as an Error
//     with an owner action. vi_capture never self-elevates.
//
// Every type in this header is our own: no PresentMon or <windows.h> type leaks out of the library.
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vi::capture {

// ---- privilege ----------------------------------------------------------------------------------------------
enum class CapturePrivilege : uint8_t { Elevated, PerfLogUsers, None };
const char* to_string(CapturePrivilege p);

struct PrivilegeReport {
  CapturePrivilege level = CapturePrivilege::None;
  bool elevated = false;               // TokenElevation of the process token
  bool perf_log_users_member = false;  // CheckTokenMembership(WinBuiltinPerfLoggingUsersSid)
  bool admin_deny_only = false;        // Administrators present only as a deny-only SID (UAC-filtered admin)
  uint32_t query_error = 0;            // Win32 error of the first failed query (0 = every query succeeded)
  std::string owner_action;            // what the owner must do for live capture; empty unless level == None
};
// CreateWellKnownSid(WinBuiltinPerfLoggingUsersSid) + CheckTokenMembership; GetTokenInformation(TokenElevation,
// TokenGroups). level is Elevated if elevated, else PerfLogUsers if a member, else None.
PrivilegeReport probe_capture_privilege();

// ---- configuration ------------------------------------------------------------------------------------------
struct Error {
  uint32_t code = 0;  // Win32 error code (0 when the failure is not a Win32 error)
  std::string message;
  std::string owner_action;  // non-empty when the owner can fix it (e.g. Performance Log Users membership)
};

inline constexpr std::wstring_view kSessionPrefix = L"VI-Capture-";

struct CaptureConfig {
  // Processes whose presents are reported. Ignored when all_processes is true. More can be added after start()
  // with EtwPresentCapture::add_target_pid (e.g. a launcher that spawns the game later).
  std::vector<uint32_t> target_pids;
  bool all_processes = false;  // report every process (ETL analysis; the gold-ETL test)
  std::wstring session_name;   // empty: L"VI-Capture-<own pid>" (stop_stale_sessions relies on this pattern)
  std::filesystem::path etl_in;  // empty: live real-time session
  // Real-time only: when StartTraceW reports ERROR_ALREADY_EXISTS, run stop_stale_sessions() once and retry once
  // (design rule). Tests set this to false so they can never stop a session they did not create.
  bool stop_stale_on_conflict = true;

  // 1:1 onto PMTraceConsumer::mTrackDisplay, mTrackGPU, mTrackGPUVideo, mTrackInput, mTrackFrameType,
  // mTrackAppTiming, mTrackPcLatency and mTrackD3D12ShaderCompilation (PresentMonTraceConsumer.hpp:332-342 in
  // v2.6.1). track_gpu_video changes what GPUDuration means (any node vs non-video nodes,
  // PresentMonTraceConsumer.hpp:181-182), so MsGPUBusy depends on it. As in the PresentMon console,
  // track_gpu forces track_display on and track_gpu_video requires track_gpu (start() normalises the copy).
  bool track_display = true;
  bool track_gpu = true;
  bool track_gpu_video = false;
  bool track_input = true;
  bool track_frame_type = true;
  bool track_app_timing = true;
  bool track_pc_latency = false;
  bool track_pso = true;

  size_t ring_size = 4096;  // PMTraceConsumer circular buffer size (power of two; the console default is 2048)
  double deferral_s = 2.0;  // PMTraceConsumer::mDeferralTimeLimit in seconds (the console uses 2 s)
  uint32_t poll_ms = 100;   // dequeue period of the poll thread (the console sleeps 100 ms)
};

// One row of PresentMon's default CSV (Tests/Gold/test_case_0.csv:1, Application .. MsInstrumentedLatency,
// with --qpc_time) plus a few fields PresentMon does not print. NaN means "NA" (the console prints NA).
struct FrameRecord {
  std::string application;  // process image name ("<unknown>" when no process event / lookup named it)
  uint32_t process_id = 0;
  uint64_t swap_chain_address = 0;
  std::string present_runtime;  // "DXGI", "D3D9" or "Other"
  int32_t sync_interval = 0;
  uint32_t present_flags = 0;
  bool allows_tearing = false;
  std::string present_mode;  // e.g. "Hardware: Independent Flip", "Composed: Flip"
  std::string frame_type;    // "Application", "Intel XeSS-FG", "AMD AFMF" or "Unknown"
  uint64_t time_in_qpc = 0;  // TimeInQPC: PresentStartTime
  double ms_between_simulation_start = 0;
  double ms_between_presents = 0;
  double ms_between_display_change = 0;
  double ms_in_present_api = 0;
  double ms_render_present_latency = 0;
  double ms_until_displayed = 0;
  double ms_pc_latency = 0;
  uint64_t cpu_start_qpc = 0;
  double ms_between_app_start = 0;
  double ms_cpu_busy = 0;
  double ms_cpu_wait = 0;
  double ms_gpu_latency = 0;
  double ms_gpu_time = 0;
  double ms_gpu_busy = 0;
  double ms_gpu_wait = 0;
  double ms_video_busy = 0;
  double ms_animation_error = 0;
  double animation_time = 0;
  double ms_flip_delay = 0;
  double ms_all_input_to_photon_latency = 0;
  double ms_click_to_photon_latency = 0;
  double ms_instrumented_latency = 0;

  // Not in PresentMon's default CSV:
  // PresentData's logical frame id (PresentEvent::FrameId). It comes from a process-wide counter
  // (PresentMonTraceConsumer.cpp:27, gNextFrameId): unique within a capture, but a later capture in the same
  // process continues the numbering, so compare FrameIds only within one capture.
  uint32_t frame_id = 0;
  uint32_t app_frame_id = 0;  // Intel-PresentMon provider frame id (0 when the app does not emit it)
  bool displayed = false;     // this row is a display instance that reached the screen
  bool dropped = false;       // the present's final state is not "Presented" (V1 "Dropped" semantics)
  bool is_app_frame = false;  // the application's own frame (not a generated / repeated display instance)
  uint64_t screen_qpc = 0;    // QPC the frame reached the screen (0 when not displayed)
  uint64_t present_start_qpc = 0;
  uint64_t pso_compile_count = 0;  // D3D12 PSO compilations attributed to this app frame (track_pso)
  double ms_display_latency = 0;   // CPU start -> screen (PresentMon "DisplayLatency"), NaN when not displayed
  double ms_displayed_time = 0;    // how long it stayed on screen, NaN when not displayed
};

// ETW / consumer health. Any loss makes a run invalid (design: fail a run on any EventsLost, BuffersLost or
// overflowed present).
struct Health {
  uint64_t events_lost = 0;
  uint64_t buffers_lost = 0;
  uint64_t overflowed_presents = 0;
  double max_buffer_fill_pct = 0;  // highest ETW buffer fill observed while polling (real-time only)
  // End of a real-time trace (set once stop() has returned; see stop()): presents of reported processes that
  // PresentData had completed but still deferred and that stop() released, and presents PresentData was still
  // tracking without having completed them (they produce no record). Informational: not part of valid().
  uint64_t released_at_end = 0;
  uint64_t incomplete_at_end = 0;
  bool valid() const { return events_lost == 0 && buffers_lost == 0 && overflowed_presents == 0; }
};

// ---- capture ------------------------------------------------------------------------------------------------
// Thread model: start() opens the session; thread 1 runs ProcessTrace, thread 2 dequeues every poll_ms and
// turns presents into FrameRecords (the PresentMon console's OutputThread algorithm). Both threads get soft
// affinity to the efficiency core class with default QoS: on this machine the LP-E cores have no L3, so the
// consumer does not evict the game's P-core L3 (12 MiB, config/hardware_profile.json); never EcoQoS (risk of
// buffer loss), never TIME_CRITICAL.
// The library installs no console-control or atexit handler: executables own signal handling and call stop().
// All member functions are safe to call from one controlling thread; poll()/health()/process_names() may be
// called concurrently with the internal threads. An object captures once (start, stop; no restart).
// One capture at a time per process: PresentData keeps process-global state (a non-atomic frame-id counter), so
// start() returns ERROR_BUSY while another EtwPresentCapture of this process is running.
class EtwPresentCapture {
 public:
  EtwPresentCapture();
  ~EtwPresentCapture();  // stop() if still running
  EtwPresentCapture(const EtwPresentCapture&) = delete;
  EtwPresentCapture& operator=(const EtwPresentCapture&) = delete;

  // Real-time: on ERROR_ALREADY_EXISTS stops stale sessions once and retries once (unless
  // config.stop_stale_on_conflict is false). ERROR_ACCESS_DENIED maps to
  // Error{code, "real-time ETW needs Performance Log Users or elevation", owner_action}.
  std::expected<void, Error> start(const CaptureConfig& config);
  // Adds a process to the filter (safe while running; PMTraceConsumer::AddTrackedProcessForFiltering). Before
  // start(), the pid is merged into the configuration start() receives.
  void add_target_pid(uint32_t pid);
  // Moves every record produced since the last call to the END of `out`; returns how many were appended.
  size_t poll(std::vector<FrameRecord>& out);
  // True once trace processing has ended by itself (end of the ETL file) or after stop().
  bool finished() const;
  // Waits up to timeout_ms for finished(); returns finished().
  bool wait_until_finished(uint32_t timeout_ms);
  // Stops the session. With drain_until_qpc (a QPC value, real-time only), first keeps polling until every
  // reported swap chain has produced a record whose PresentStartTime >= drain_until_qpc (so every present that
  // started before it has left PresentData's deferral window and the metrics look-ahead), or has had no present
  // dequeued within deferral_s before it (idle / closed swap chain), or until deferral_s + 2 x poll_ms have
  // passed. Records produced during the final drain stay available to poll(). Idempotent.
  // The drain matters because the session is closed with CloseTrace, after which ProcessTrace receives no new
  // buffer (Microsoft Learn, CloseTrace: ERROR_CTX_CLOSE_PENDING), and a real-time session with FlushTimer 0
  // delivers non-full buffers once per second (EVENT_TRACE_PROPERTIES.FlushTimer): stop() without drain_until_qpc
  // can lose up to the last second of events.
  // End of trace (real-time): once ProcessTrace has returned, every present PresentData completed but still
  // defers (waiting for a later display-layer flip or a later present of the same process, and every present
  // completed after such a one) is released with PresentData's own deferral-expiry rule, because no later event
  // can arrive (pm_adapter/pm_session.cpp release_deferred_at_end; Health::released_at_end). Without this the last
  // presents of a run (those completed within mDeferralTimeLimit, 2 s, of the end) never produce a record. What still
  // has no record:
  //   * presents PresentData never completed (Health::incomplete_at_end), e.g. a frame still queued when its
  //     swap chain was released;
  //   * a swap chain's first present (it only seeds the metrics history) and its LAST displayed present together
  //     with any undisplayed present after it: the metrics need the next displayed present (PresentMon v2.6.1
  //     mc/UnifiedSwapChain.cpp Enqueue; the console never prints that row either).
  // A measurement must therefore end before the application's last frames: give the title a post-roll of frames
  // after the measured ones (refrender --post-roll-frames) and select the window by frame identity.
  void stop(std::optional<int64_t> drain_until_qpc = std::nullopt);
  bool running() const;

  Health health() const;
  // pid -> image name, from process start events (ETL and real-time) and Toolhelp32 lookups (real-time).
  std::unordered_map<uint32_t, std::string> process_names() const;
  // QPC frequency / start timestamp of the session's clock (the ETL's for replay); 0 before start().
  int64_t qpc_frequency() const;
  int64_t session_start_qpc() const;
  // The configuration in effect (normalised copy of what start() received).
  const CaptureConfig& config() const;
  // Status ProcessTrace returned (0 while running).
  uint32_t process_trace_status() const;

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

// True when this build contains the PresentMon subset (third_party/GameTechDev__PresentMon was present).
bool presentmon_available();
// Pinned PresentMon commit compiled in (empty when unavailable).
std::string_view presentmon_commit();

// Pids of running processes whose image file name equals exe_name (case-insensitive), from a Toolhelp32
// snapshot: no process handle is opened. Empty when none matches or the snapshot fails.
std::vector<uint32_t> find_processes_by_name(std::wstring_view exe_name);

// ---- stale ETW sessions ---------------------------------------------------------------------------------------
enum class ProcessLiveness : uint8_t {
  NotRunning,    // no such process
  RunningOurs,   // running, image is one of ours (vi_*.exe, or a test_capture_*.exe test of this component)
  RunningOther,  // running with an unrelated image (the pid was reused)
  Unknown,       // could not be determined: never stop the session
};

struct StaleSessionDecision {
  std::wstring name;
  uint32_t pid = 0;  // parsed from the name (0 when the name does not match prefix<pid>)
  bool stop = false;
  std::string reason;
};

// Pure filter (unit-tested over injected lists). A session is stopped only if its name is exactly
// prefix + <decimal pid> AND (that pid is not running, or runs an image other than ours, or is this very
// process but the session is not one this process owns). A session owned by this process (owned(name)) or a
// live second instance is never stopped; Unknown liveness is never stopped.
std::vector<StaleSessionDecision> plan_stale_sessions(
    std::span<const std::wstring> session_names, std::wstring_view prefix, uint32_t own_pid,
    const std::function<ProcessLiveness(uint32_t pid)>& liveness,
    const std::function<bool(std::wstring_view name)>& owned_by_this_process);

// Image-name rule used by the liveness probe: "vi_*.exe" or "test_capture_*.exe", case-insensitive.
bool is_capture_image_name(std::wstring_view image_file_name);

struct StaleSessionReport {
  uint32_t query_error = 0;  // QueryAllTracesW status (0 = ok)
  std::vector<StaleSessionDecision> decisions;  // sessions matching the prefix pattern only
  std::vector<std::pair<std::wstring, uint32_t>> stop_errors;  // ControlTraceW(STOP) failures
};
// QueryAllTracesW, plan_stale_sessions with a Toolhelp32 liveness probe (no process handles are opened), then
// ControlTraceW(EVENT_TRACE_CONTROL_STOP) for the sessions to stop.
StaleSessionReport stop_stale_sessions(std::wstring_view prefix = kSessionPrefix);

}  // namespace vi::capture
