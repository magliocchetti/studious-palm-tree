#pragma once
// Per-thread and per-process scheduling / power policies.
//
//  * CPU sets (SetThreadSelectedCpuSets): SOFT affinity. The scheduler keeps the thread on the selected CPU sets
//    but may still run it elsewhere (e.g. when the sets are allocated to another process). Preferred over hard
//    affinity for workers because it composes with the OS's own placement (Intel Thread Director hints).
//  * Hard pinning (SetThreadGroupAffinity) is only used where placement must be exact: per-processor CPUID
//    enumeration and micro-benchmarks (ScopedPin restores the previous affinity + CPU sets).
//  * Power throttling (EcoQoS / HighQoS) via THREAD_POWER_THROTTLING_STATE, exact semantics:
//        Default : ControlMask = 0                                   -> system decides
//        High    : ControlMask = EXECUTION_SPEED, StateMask = 0      -> never throttle (HighQoS)
//        Eco     : ControlMask = EXECUTION_SPEED, StateMask = EXECUTION_SPEED -> always throttle (EcoQoS)
//    On hybrid parts the OS maps EcoQoS threads preferentially to efficiency cores at low frequency.
//
// Handles are Win32 HANDLEs passed as void* so this header does not drag in <windows.h>; nullptr = current thread
// (or current process for the process-level functions).
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vi::runtime {

struct CpuSet;
struct CoreClass;

using NativeHandle = void*;

enum class QosLevel : uint8_t { Default, High, Eco };
const char* to_string(QosLevel q);

// --- thread level -----------------------------------------------------------------------------------------------
// Empty `ids` clears the thread's CPU set selection. Returns false (GetLastError preserved) on failure.
bool set_thread_cpu_sets(std::span<const uint32_t> ids, NativeHandle thread = nullptr);
bool set_thread_class(const CoreClass& cls, NativeHandle thread = nullptr);
// Selected CPU sets currently assigned to the thread (empty if none / error).
std::vector<uint32_t> get_thread_cpu_sets(NativeHandle thread = nullptr);

bool set_thread_qos(QosLevel q, NativeHandle thread = nullptr);
// Reads ThreadPowerThrottling back (nullopt if the OS does not support the query).
std::optional<QosLevel> get_thread_qos(NativeHandle thread = nullptr);

bool set_thread_name(std::wstring_view name, NativeHandle thread = nullptr);
std::wstring get_thread_name(NativeHandle thread = nullptr);

// THREAD_PRIORITY_* value (e.g. -1 below normal, 0 normal, 1 above normal, 2 highest).
bool set_thread_priority(int priority, NativeHandle thread = nullptr);
int get_thread_priority(NativeHandle thread = nullptr);

// MMCSS registration (AvSetMmThreadCharacteristicsW) for the CALLING thread; reverted in the destructor
// (AvRevertMmThreadCharacteristics). MMCSS boosts the thread's priority class while registered.
class MmcssScope {
 public:
  explicit MmcssScope(const wchar_t* task = L"Games");
  ~MmcssScope();
  MmcssScope(const MmcssScope&) = delete;
  MmcssScope& operator=(const MmcssScope&) = delete;
  bool active() const { return handle_ != nullptr; }
  uint32_t task_index() const { return task_index_; }
  uint32_t error() const { return error_; }
  void revert();

 private:
  NativeHandle handle_ = nullptr;
  unsigned long task_index_ = 0;
  uint32_t error_ = 0;
};

struct ThreadPolicy {
  std::wstring name;                         // empty: unchanged
  std::vector<uint32_t> cpu_set_ids;         // explicit soft affinity (wins over efficiency_class)
  std::optional<uint8_t> efficiency_class;   // soft affinity to every CPU set of that class
  std::optional<QosLevel> qos;
  std::optional<int> priority;
};

struct PolicyResult {
  bool ok = true;
  uint32_t cpu_sets_error = 0;  // Win32 error codes (0 = success / not requested)
  uint32_t qos_error = 0;
  uint32_t priority_error = 0;
  long name_hresult = 0;
};
PolicyResult apply_thread_policy(const ThreadPolicy& p, NativeHandle thread = nullptr);

// Hard-pins the CALLING thread to exactly one logical processor (SetThreadGroupAffinity) and clears its CPU set
// selection; the destructor restores the previous group affinity and CPU sets. `pinned()` reports whether the thread
// was observed running on the requested processor.
class ScopedPin {
 public:
  explicit ScopedPin(const CpuSet& cs);
  ~ScopedPin();
  ScopedPin(const ScopedPin&) = delete;
  ScopedPin& operator=(const ScopedPin&) = delete;
  bool pinned() const { return pinned_; }

 private:
  uint64_t prev_mask_ = 0;
  uint16_t prev_group_ = 0;
  bool have_prev_ = false;
  bool pinned_ = false;
  std::vector<uint32_t> prev_sets_;
};

// --- process level ----------------------------------------------------------------------------------------------
// PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION semantics:
//   SystemManaged : bit not in ControlMask -> OS default (Win11 may ignore timer-resolution requests of
//                   occluded/inaudible processes)
//   AlwaysHonor   : ControlMask |= IGNORE_TIMER_RESOLUTION, StateMask without it -> requests always honoured
//   AllowIgnore   : ControlMask |= IGNORE_TIMER_RESOLUTION, StateMask |= it      -> OS may ignore requests
enum class TimerResolutionPolicy : uint8_t { SystemManaged, AlwaysHonor, AllowIgnore };

struct ProcessPowerPolicy {
  QosLevel execution_speed = QosLevel::High;  // High = disable execution-speed throttling for the game process
  TimerResolutionPolicy timer_resolution = TimerResolutionPolicy::AlwaysHonor;
};

struct PowerThrottlingState {
  uint32_t version = 0;
  uint32_t control_mask = 0;
  uint32_t state_mask = 0;
};

// Current process (forward to the handle-taking versions below with process = nullptr).
bool set_process_power_policy(const ProcessPowerPolicy& p);
std::optional<PowerThrottlingState> get_process_power_throttling();

// --- process level, any process ---------------------------------------------------------------------------------
// `process` is a Win32 process HANDLE opened by the caller with the access each API documents; nullptr means the
// current process. On failure the functions return false / nullopt and store GetLastError() in *win32_error
// (when non-null); on success *win32_error is set to 0. GetLastError() is also preserved for the caller.
//
// Default CPU sets (SetProcessDefaultCpuSets): soft affinity for every thread of the process that has no
// explicit selection of its own. Empty `ids` clears the default; the getter returns an empty vector for "none".
bool set_process_default_cpu_sets(std::span<const uint32_t> ids, NativeHandle process = nullptr,
                                  uint32_t* win32_error = nullptr);
std::optional<std::vector<uint32_t>> get_process_default_cpu_sets(NativeHandle process = nullptr,
                                                                  uint32_t* win32_error = nullptr);

// ProcessPowerThrottling (SetProcessInformation / GetProcessInformation). The policy setter keeps the Phase 0
// fallback: a build that rejects IGNORE_TIMER_RESOLUTION gets the execution-speed part alone.
bool set_process_power_throttling(NativeHandle process, const ProcessPowerPolicy& p, uint32_t* win32_error = nullptr);
std::optional<PowerThrottlingState> get_process_power_throttling(NativeHandle process, uint32_t* win32_error = nullptr);
// Exact state write (ControlMask / StateMask as read back by the getter): used to restore a journaled state.
bool set_process_power_throttling_state(NativeHandle process, const PowerThrottlingState& s,
                                        uint32_t* win32_error = nullptr);

// Priority class (SetPriorityClass / GetPriorityClass): *_PRIORITY_CLASS values, e.g. NORMAL_PRIORITY_CLASS.
bool set_priority_class(uint32_t priority_class, NativeHandle process = nullptr, uint32_t* win32_error = nullptr);
std::optional<uint32_t> get_priority_class(NativeHandle process = nullptr, uint32_t* win32_error = nullptr);

// Memory priority (ProcessMemoryPriority, MEMORY_PRIORITY_INFORMATION): MEMORY_PRIORITY_LOWEST (0) ..
// MEMORY_PRIORITY_NORMAL (5), winnt.h. A lower priority makes the process's pages leave the working set first.
inline constexpr uint32_t kMemoryPriorityLow = 2;     // MEMORY_PRIORITY_LOW
inline constexpr uint32_t kMemoryPriorityNormal = 5;  // MEMORY_PRIORITY_NORMAL
bool set_process_memory_priority(uint32_t priority, NativeHandle process = nullptr, uint32_t* win32_error = nullptr);
std::optional<uint32_t> get_process_memory_priority(NativeHandle process = nullptr, uint32_t* win32_error = nullptr);

// --- precise sleeping (frame pacing) ----------------------------------------------------------------------------
// High-resolution waitable timer (CREATE_WAITABLE_TIMER_HIGH_RESOLUTION) for the bulk of the wait, then a QPC spin
// (with PAUSE) for the final `spin_tail_ns` to absorb timer wake-up jitter.
inline constexpr int64_t kDefaultSpinTailNs = 250'000;

class PreciseSleeper {
 public:
  PreciseSleeper();
  ~PreciseSleeper();
  PreciseSleeper(const PreciseSleeper&) = delete;
  PreciseSleeper& operator=(const PreciseSleeper&) = delete;
  bool high_resolution() const { return high_res_; }
  // Returns the overshoot past the deadline in nanoseconds (>= 0).
  int64_t sleep_until_qpc(int64_t qpc_deadline, int64_t spin_tail_ns = kDefaultSpinTailNs);
  int64_t sleep_ns(int64_t ns, int64_t spin_tail_ns = kDefaultSpinTailNs);

 private:
  NativeHandle timer_ = nullptr;
  bool high_res_ = false;
};

// Uses a thread_local PreciseSleeper. Returns the overshoot in ns.
int64_t precise_sleep(int64_t ns, int64_t spin_tail_ns = kDefaultSpinTailNs);
int64_t precise_sleep_until_qpc(int64_t qpc_deadline, int64_t spin_tail_ns = kDefaultSpinTailNs);

}  // namespace vi::runtime
