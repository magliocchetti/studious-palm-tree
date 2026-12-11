#pragma once
// vi::procctl — limited-rights control of OTHER processes (the game, the stand-in renderer, background apps).
//
// PRINCIPLE: change everything except the game. Touch the game only with access rights an anti-cheat
// ObRegisterCallbacks filter cannot strip: Microsoft's OB_PRE_CREATE_HANDLE_INFORMATION documentation lists
// PROCESS_SET_INFORMATION among the strippable rights but not PROCESS_SET_LIMITED_INFORMATION or
// PROCESS_QUERY_LIMITED_INFORMATION (docs/research/PHASE1_RESEARCH_DIGEST.md, process-control section). Every change
// is read back, and every change is written to the vi::UndoJournal BEFORE it is applied.
//
// Access tiers (the ONLY masks procctl ever passes to OpenProcess / DuplicateHandle):
//   T0 no handle      : nothing is opened (power mode, background shaping of OTHER processes, Toolhelp polling).
//   T1 query-limited  : PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE — GetProcessTimes, QueryFullProcessImageNameW,
//                       GetPriorityClass, GetProcessDefaultCpuSets, GetProcessInformation, GetSystemCpuSetInformation,
//                       waiting for exit (MS Learn: each API's hProcess parameter).
//   T2 set-limited    : T1 | PROCESS_SET_LIMITED_INFORMATION — SetProcessDefaultCpuSets.
//   T3 set-information: T2 | PROCESS_SET_INFORMATION — SetPriorityClass, SetProcessInformation (QoS / timer
//                       resolution / memory priority). Anti-cheat titles are capped at T2.
// No tier contains VM_READ, VM_WRITE, VM_OPERATION, CREATE_THREAD, DUP_HANDLE or SUSPEND_RESUME (static_assert below);
// procctl never enables SeDebugPrivilege, never opens thread handles of other processes, never uses hard affinity,
// IFEO PerfOptions, undocumented registry keys or D3DKMTSetProcessSchedulingPriorityClass.
//
// PID reuse: every handle procctl opens is verified against the identity's create_time THROUGH THE NEW HANDLE (the
// handle pins the process object, so a match proves identity) before the handle is used for anything else.
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"
#include "vi/core/win.h"
#include "vi/runtime/thread_policy.h"

namespace vi {
class UndoJournal;
struct JournalEntry;
}  // namespace vi

namespace vi::procctl {

using NativeHandle = void*;  // Win32 HANDLE

// ---- errors -----------------------------------------------------------------------------------------------------
enum class Errc : uint8_t {
  ok,
  win32,            // other Win32 failure (see win32)
  access_denied,    // ERROR_ACCESS_DENIED: logged, never retried, never escalated
  not_found,        // no such process (exited)
  pid_reused,       // the PID now belongs to a process with a different create_time
  invalid_request,  // the request itself is malformed or not allowed (e.g. HIGH priority without explicit_high)
  tier_cap,         // the knob needs a higher tier than the policy allows
  journal,          // the undo journal is missing or could not record: nothing was changed
  timeout,
  cancelled,
  refused,          // a policy refusal (elevated token, kernel anti-cheat, ...)
};
const char* to_string(Errc e);

struct Error {
  Errc code = Errc::ok;
  uint32_t win32 = 0;   // GetLastError() value when relevant
  std::string message;  // never contains absolute user paths
  bool failed() const { return code != Errc::ok; }
};
std::string to_string(const Error& e);  // "<code>: <message>"

// ---- tiers ------------------------------------------------------------------------------------------------------
enum class Tier : uint8_t { T0_NoHandle = 0, T1_QueryLimited = 1, T2_SetLimited = 2, T3_SetInformation = 3 };
const char* to_string(Tier t);

// Rights procctl must never request on any process it did not create itself.
inline constexpr uint32_t kForbiddenAccess = PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION |
                                             PROCESS_CREATE_THREAD | PROCESS_DUP_HANDLE | PROCESS_SUSPEND_RESUME;

constexpr uint32_t access_mask(Tier t) {
  switch (t) {
    case Tier::T0_NoHandle: return 0;
    case Tier::T1_QueryLimited: return PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
    case Tier::T2_SetLimited: return PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_SET_LIMITED_INFORMATION;
    case Tier::T3_SetInformation:
      return PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_SET_LIMITED_INFORMATION |
             PROCESS_SET_INFORMATION;
  }
  return 0;
}

static_assert((access_mask(Tier::T0_NoHandle) & kForbiddenAccess) == 0, "T0 must not contain forbidden rights");
static_assert((access_mask(Tier::T1_QueryLimited) & kForbiddenAccess) == 0, "T1 must not contain forbidden rights");
static_assert((access_mask(Tier::T2_SetLimited) & kForbiddenAccess) == 0, "T2 must not contain forbidden rights");
static_assert((access_mask(Tier::T3_SetInformation) & kForbiddenAccess) == 0, "T3 must not contain forbidden rights");
// Each tier is a strict superset of the one below it.
static_assert((access_mask(Tier::T2_SetLimited) & access_mask(Tier::T1_QueryLimited)) ==
              access_mask(Tier::T1_QueryLimited));
static_assert((access_mask(Tier::T3_SetInformation) & access_mask(Tier::T2_SetLimited)) ==
              access_mask(Tier::T2_SetLimited));
// PROCESS_TERMINATE is not part of any tier either: procctl never terminates a process it did not create.
static_assert((access_mask(Tier::T3_SetInformation) & PROCESS_TERMINATE) == 0);

// ---- identity ---------------------------------------------------------------------------------------------------
struct ProcessIdentity {
  uint32_t pid = 0;
  std::wstring image_name;   // file name, e.g. L"notepad.exe" (Toolhelp szExeFile or derived from image_path)
  std::wstring image_path;   // QueryFullProcessImageNameW through a T1 handle; empty when unavailable
  uint64_t create_time = 0;  // GetProcessTimes creation FILETIME (100 ns units since 1601); 0 = unknown
};
json::Value to_json(const ProcessIdentity& id);  // image_path is NOT included (it can contain the user name)
// "pid:<pid>:<create_time>" — the undo-journal key of a process.
std::string identity_key(const ProcessIdentity& id);

// Opens a T1 handle, reads create_time + image path, closes the handle.
std::expected<ProcessIdentity, Error> identify(uint32_t pid);

// Opens `id.pid` with exactly access_mask(tier) and verifies create_time through the new handle before returning it.
// T0 is rejected (invalid_request); an unknown create_time (0) is rejected because PID reuse could not be detected.
std::expected<UniqueHandle, Error> open_process(const ProcessIdentity& id, Tier tier);

// ---- enumeration ------------------------------------------------------------------------------------------------
struct ProcessInfo {
  ProcessIdentity identity;  // create_time/image_path only when details were queried and the T1 open succeeded
  uint32_t parent_pid = 0;   // th32ParentProcessID (may be stale: always validate with create_time)
  uint32_t query_error = 0;  // Win32 error of the T1 detail query (0 = ok or not queried)
};
struct SnapshotOptions {
  bool query_details = true;  // false: Toolhelp only, no handle is opened to any process
  // With query_details: when set, ONLY these PIDs get the short-lived T1 detail open; every other entry stays
  // Toolhelp-only (no handle). Without it, EVERY process on the machine is opened with T1 — including anti-cheat
  // services, which observe even limited handles (research digest): prefer a PID list or query_details = false.
  std::optional<std::vector<uint32_t>> detail_pids;
};
// Toolhelp32 process snapshot (+ QueryFullProcessImageNameW / GetProcessTimes through short-lived T1 handles).
std::expected<std::vector<ProcessInfo>, Error> snapshot_processes(const SnapshotOptions& options = {});

// The th32ParentProcessID chain of `id`, nearest first. A parent is accepted only if both create_times are known and
// the parent's is not later than the child's (a later one means the parent PID was reused); the walk stops at the
// first rejected or missing parent. Needs details in `snapshot`.
std::vector<ProcessIdentity> ancestors(const ProcessIdentity& id, const std::vector<ProcessInfo>& snapshot);
// Same, from a fresh snapshot. Only `id` and the PIDs on its Toolhelp parent chain are opened (T1, short-lived): no
// other process on the machine gets a handle.
std::expected<std::vector<ProcessIdentity>, Error> ancestors(const ProcessIdentity& id);
// Every process in `snapshot` whose validated ancestor chain reaches `id` (pid AND create_time).
std::vector<ProcessIdentity> descendants(const ProcessIdentity& id, const std::vector<ProcessInfo>& snapshot);

// Polls Toolhelp (no handles) until `matcher` accepts an entry, then identifies it through a T1 handle. The matcher
// sees pid, parent_pid and image_name (create_time is 0 at that point).
using Matcher = std::function<bool(const ProcessInfo&)>;
Matcher match_image_name(std::wstring image_name);  // case-insensitive file-name match
std::expected<ProcessIdentity, Error> wait_for_process(const Matcher& matcher, std::chrono::milliseconds timeout,
                                                       std::chrono::milliseconds poll = std::chrono::milliseconds(100),
                                                       std::stop_token stop = {});

// ---- state ------------------------------------------------------------------------------------------------------
// Per-process scheduling state. A field is nullopt when it was not read (or, in a change set, not changed); the
// matching *_error holds the Win32 error of a failed read.
struct ProcessState {
  std::optional<uint32_t> priority_class;                 // *_PRIORITY_CLASS
  std::optional<std::vector<uint32_t>> default_cpu_sets;  // ascending; empty = no process default CPU sets
  std::optional<runtime::PowerThrottlingState> power_throttling;
  std::optional<uint32_t> memory_priority;  // MEMORY_PRIORITY_*
  uint32_t priority_class_error = 0;
  uint32_t default_cpu_sets_error = 0;
  uint32_t power_throttling_error = 0;
  uint32_t memory_priority_error = 0;
};
bool same_values(const ProcessState& a, const ProcessState& b);  // compares the values only (not the errors)
json::Value to_json(const ProcessState& s);
std::optional<ProcessState> state_from_json(const json::Value& v);

// T1 handle opened, used and closed immediately.
std::expected<ProcessState, Error> query_state(const ProcessIdentity& id);

// ---- knobs ------------------------------------------------------------------------------------------------------
// CPU-set IDs always come from the OS topology classes (vi::runtime::system_topology()), never from fixed indices.
// No choice is a default: on the 258V, P-only (4 P-cores, the only ones that reach the 12 MiB L3) can oversubscribe an
// engine with 8+ workers, and E-only puts the game on the LP-E cluster, which has no L3 at all
// (config/hardware_profile.json). CPU sets are a measured sweep dimension.
enum class CpuSetChoice : uint8_t { Unset, POnly, EOnly, All, ExplicitIds };  // Unset = clear the process default
enum class PriorityChoice : uint8_t { Normal, AboveNormal, High };  // REALTIME is not representable on purpose
enum class QosChoice : uint8_t { System, High, Eco };               // System = let the OS decide (ControlMask bit 0)
const char* to_string(CpuSetChoice c);
const char* to_string(PriorityChoice c);
const char* to_string(QosChoice c);
const char* to_string(runtime::TimerResolutionPolicy p);

struct KnobRequest {
  std::optional<CpuSetChoice> cpu_sets;          // nullopt = leave untouched                       (T2)
  std::vector<uint32_t> explicit_cpu_set_ids;    // ExplicitIds only; every ID must exist
  std::optional<PriorityChoice> priority;        //                                                  (T3)
  bool explicit_high = false;                    // High is refused unless this is set
  std::optional<QosChoice> qos;                  // execution-speed throttling                     (T3)
  std::optional<runtime::TimerResolutionPolicy> timer_resolution;  // IGNORE_TIMER_RESOLUTION     (T3)
  std::optional<uint32_t> memory_priority;       // MEMORY_PRIORITY_LOWEST..NORMAL (0..5)          (T3)
  bool empty() const {
    return !cpu_sets && !priority && !qos && !timer_resolution && !memory_priority;
  }
};

// Resolves a CPU-set choice to IDs (ascending). Unset -> empty vector.
std::expected<std::vector<uint32_t>, Error> resolve_cpu_sets(CpuSetChoice choice, const std::vector<uint32_t>& explicit_ids);

struct KnobOutcome {
  std::string knob;  // "cpu_sets" | "priority" | "qos" | "timer_resolution" | "memory_priority"
  json::Value requested;
  json::Value achieved;  // read back after the change through the same handle (null when unreadable)
  Tier tier_required = Tier::T0_NoHandle;
  Tier tier_used = Tier::T0_NoHandle;  // T0 = not attempted
  bool attempted = false;
  bool ok = false;  // attempted, the call succeeded and the read-back equals the request
  Error error;
};

// apply() makes exactly ONE OpenProcess attempt (the lowest tier covering every eligible knob, never above the cap);
// ACCESS_DENIED is logged and never retried or escalated, for any target.
struct ApplyPolicy {
  Tier max_tier = Tier::T3_SetInformation;
  bool anti_cheat = false;          // caps at T2 (PROCESS_SET_INFORMATION is strippable by ObRegisterCallbacks)
  UndoJournal* journal = nullptr;   // REQUIRED: the change is recorded here before it is applied
};

struct KnobResult {
  ProcessIdentity identity;
  Tier tier_used = Tier::T0_NoHandle;
  std::vector<KnobOutcome> knobs;
  ProcessState before;                  // state read through the handle before any change
  std::optional<uint64_t> journal_id;   // the "process_state" record of this change
  Error error;                          // whole-call failure (identity, open, journal); knobs then not applied
  bool all_ok() const;
  const KnobOutcome* find(std::string_view knob) const;
};
json::Value to_json(const KnobResult& r);

// Applies `request` to the process. Records requested / achieved / error / tier_used per knob.
KnobResult apply(const ProcessIdentity& id, const KnobRequest& request, const ApplyPolicy& policy);
// Same, on a handle the caller already holds with at least T1 rights (used by launch_direct on its creation handle).
// `handle_tier` states which tier the handle grants; the identity is still verified through the handle.
KnobResult apply_on_handle(NativeHandle process, Tier handle_tier, const ProcessIdentity& id,
                           const KnobRequest& request, const ApplyPolicy& policy);

// Puts the journaled "before" state back and marks the record restored.
std::expected<void, Error> restore(const KnobResult& result, UndoJournal& journal);

// ---- undo-journal integration -----------------------------------------------------------------------------------
inline constexpr std::string_view kJournalKindProcessState = "process_state";
enum class RestoreOutcome : uint8_t { Restored, SkippedExited, SkippedPidReused };
const char* to_string(RestoreOutcome o);
// Restores one "process_state" entry. A process that exited or whose PID was reused is skipped (success): the change
// died with the process. Identity is checked through a T1 handle first; only the fields that no longer hold their
// journaled "before" value are written (none: Restored without opening the write tier), then all are read back.
std::expected<RestoreOutcome, Error> restore_process_state(const JournalEntry& entry);
void register_process_state_restorer(UndoJournal& journal);

// ---- watching ---------------------------------------------------------------------------------------------------
enum class WatchMode : uint8_t {
  PollToolhelp,  // anti-cheat targets: Toolhelp poll + short-lived T1 create_time check, no handle held
  WaitHandle,    // other targets: one T1 handle held and waited on
};
enum class WatchStatus : uint8_t { Running, Exited, TimedOut, Cancelled };
const char* to_string(WatchStatus s);

class ExitWatcher {
 public:
  ExitWatcher(ProcessIdentity target, WatchMode mode,
              std::chrono::milliseconds poll_interval = std::chrono::milliseconds(250));
  ~ExitWatcher();
  ExitWatcher(const ExitWatcher&) = delete;
  ExitWatcher& operator=(const ExitWatcher&) = delete;

  // One check: Running or Exited.
  WatchStatus poll();
  // Blocks until the process exits, the timeout elapses or `stop` is requested.
  WatchStatus wait(std::chrono::milliseconds timeout, std::stop_token stop = {});

  WatchMode mode() const { return mode_; }
  uint64_t polls() const { return polls_; }
  bool holds_handle() const { return handle_.valid(); }

 private:
  bool exited_by_toolhelp();
  ProcessIdentity target_;
  WatchMode mode_;
  std::chrono::milliseconds interval_;
  UniqueHandle handle_;  // WaitHandle mode only
  uint32_t parent_pid_ = 0;
  bool have_parent_ = false;
  uint64_t polls_ = 0;
};

// ---- misc -------------------------------------------------------------------------------------------------------
struct GameModeInfo {
  std::vector<uint32_t> allocated_cpu_sets;            // SYSTEM_CPU_SET_INFORMATION Allocated
  std::vector<uint32_t> allocated_to_target_cpu_sets;  // ... AllocatedToTargetProcess (for this process)
  std::string effective_power_mode;                    // vi::runtime::probe_power() name; empty when unknown
  std::optional<bool> effective_mode_is_game_mode;     // nullopt = unknown
};
json::Value to_json(const GameModeInfo& g);
// GetSystemCpuSetInformation with a T1 handle + the effective power mode.
std::expected<GameModeInfo, Error> query_game_mode(const ProcessIdentity& id);

// GetForegroundWindow + GetWindowThreadProcessId (nullopt when there is no foreground window).
std::optional<uint32_t> foreground_pid();

// PostMessageW(WM_CLOSE) to the process's visible top-level windows, or to all of its (hidden) top-level windows when
// none is visible; the identity is verified first through a T1 handle that is held (pinning the PID against reuse) until
// the messages are posted. Returns the number of windows posted to. Never terminates anything (TerminateProcess is
// never used on a target).
std::expected<uint32_t, Error> request_close(const ProcessIdentity& id);

}  // namespace vi::procctl
