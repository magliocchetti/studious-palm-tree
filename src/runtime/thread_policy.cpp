#include "vi/runtime/thread_policy.h"

#include <windows.h>
#include <avrt.h>
#include <immintrin.h>

#include <algorithm>

#include "vi/core/log.h"
#include "vi/core/timer.h"
#include "vi/runtime/topology.h"

namespace vi::runtime {
namespace {

HANDLE resolve(NativeHandle h) { return h ? static_cast<HANDLE>(h) : GetCurrentThread(); }
HANDLE resolve_process(NativeHandle h) { return h ? static_cast<HANDLE>(h) : GetCurrentProcess(); }

// Records the outcome in *err (0 on success) and keeps GetLastError() intact for callers that use it.
bool report(bool ok, uint32_t* err) {
  const DWORD e = ok ? 0 : GetLastError();
  if (err) *err = e;
  if (!ok) SetLastError(e);
  return ok;
}

}  // namespace

const char* to_string(QosLevel q) {
  switch (q) {
    case QosLevel::High: return "high";
    case QosLevel::Eco: return "eco";
    default: return "default";
  }
}

// ---- CPU sets ----------------------------------------------------------------------------------------------------

bool set_thread_cpu_sets(std::span<const uint32_t> ids, NativeHandle thread) {
  // ULONG and uint32_t are both 32-bit unsigned on Windows; copy anyway to stay strictly typed.
  std::vector<ULONG> v(ids.begin(), ids.end());
  return SetThreadSelectedCpuSets(resolve(thread), v.empty() ? nullptr : v.data(), static_cast<ULONG>(v.size())) != FALSE;
}

bool set_thread_class(const CoreClass& cls, NativeHandle thread) { return set_thread_cpu_sets(cls.cpu_set_ids, thread); }

std::vector<uint32_t> get_thread_cpu_sets(NativeHandle thread) {
  HANDLE h = resolve(thread);
  ULONG needed = 0;
  std::vector<ULONG> v(64);
  for (int attempt = 0; attempt < 4; ++attempt) {
    if (GetThreadSelectedCpuSets(h, v.data(), static_cast<ULONG>(v.size()), &needed)) {
      v.resize(needed);
      return {v.begin(), v.end()};
    }
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return {};
    v.resize(std::max<size_t>(needed, v.size() * 2));
  }
  return {};
}

// ---- QoS ---------------------------------------------------------------------------------------------------------

bool set_thread_qos(QosLevel q, NativeHandle thread) {
  THREAD_POWER_THROTTLING_STATE s{};
  s.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
  switch (q) {
    case QosLevel::Default:  // let the system manage: no bit under control
      s.ControlMask = 0;
      s.StateMask = 0;
      break;
    case QosLevel::High:  // take control of EXECUTION_SPEED and turn throttling OFF
      s.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
      s.StateMask = 0;
      break;
    case QosLevel::Eco:  // take control of EXECUTION_SPEED and turn throttling ON
      s.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
      s.StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
      break;
  }
  return SetThreadInformation(resolve(thread), ThreadPowerThrottling, &s, sizeof s) != FALSE;
}

std::optional<QosLevel> get_thread_qos(NativeHandle thread) {
  THREAD_POWER_THROTTLING_STATE s{};
  s.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
  if (!GetThreadInformation(resolve(thread), ThreadPowerThrottling, &s, sizeof s)) return std::nullopt;
  if (!(s.ControlMask & THREAD_POWER_THROTTLING_EXECUTION_SPEED)) return QosLevel::Default;
  return (s.StateMask & THREAD_POWER_THROTTLING_EXECUTION_SPEED) ? QosLevel::Eco : QosLevel::High;
}

// ---- naming / priority -------------------------------------------------------------------------------------------

bool set_thread_name(std::wstring_view name, NativeHandle thread) {
  const std::wstring n(name);  // must be NUL-terminated
  return SUCCEEDED(SetThreadDescription(resolve(thread), n.c_str()));
}

std::wstring get_thread_name(NativeHandle thread) {
  PWSTR p = nullptr;
  if (FAILED(GetThreadDescription(resolve(thread), &p)) || !p) return {};
  std::wstring s(p);
  LocalFree(p);
  return s;
}

bool set_thread_priority(int priority, NativeHandle thread) { return SetThreadPriority(resolve(thread), priority) != FALSE; }

int get_thread_priority(NativeHandle thread) { return GetThreadPriority(resolve(thread)); }

// ---- MMCSS -------------------------------------------------------------------------------------------------------

MmcssScope::MmcssScope(const wchar_t* task) {
  DWORD idx = 0;
  HANDLE h = AvSetMmThreadCharacteristicsW(task, &idx);
  if (h) {
    handle_ = h;
    task_index_ = idx;
  } else {
    error_ = GetLastError();
  }
}

void MmcssScope::revert() {
  if (handle_) {
    if (!AvRevertMmThreadCharacteristics(static_cast<HANDLE>(handle_)))
      VI_WARN("AvRevertMmThreadCharacteristics failed: %lu", GetLastError());
    handle_ = nullptr;
  }
}

MmcssScope::~MmcssScope() { revert(); }

// ---- composite -----------------------------------------------------------------------------------------------------

PolicyResult apply_thread_policy(const ThreadPolicy& p, NativeHandle thread) {
  PolicyResult r;
  if (!p.cpu_set_ids.empty()) {
    if (!set_thread_cpu_sets(p.cpu_set_ids, thread)) r.cpu_sets_error = GetLastError();
  } else if (p.efficiency_class) {
    const CoreClass* c = system_topology().find_class(*p.efficiency_class);
    if (!c) r.cpu_sets_error = ERROR_INVALID_PARAMETER;
    else if (!set_thread_class(*c, thread)) r.cpu_sets_error = GetLastError();
  }
  if (p.qos && !set_thread_qos(*p.qos, thread)) r.qos_error = GetLastError();
  if (p.priority && !set_thread_priority(*p.priority, thread)) r.priority_error = GetLastError();
  if (!p.name.empty()) {
    const HRESULT hr = SetThreadDescription(resolve(thread), p.name.c_str());
    if (FAILED(hr)) r.name_hresult = hr;
  }
  r.ok = !r.cpu_sets_error && !r.qos_error && !r.priority_error && !r.name_hresult;
  return r;
}

// ---- hard pin ------------------------------------------------------------------------------------------------------

ScopedPin::ScopedPin(const CpuSet& cs) {
  HANDLE self = GetCurrentThread();
  prev_sets_ = get_thread_cpu_sets(nullptr);
  // Clear the soft selection first: hard affinity and selected CPU sets must not contradict each other.
  SetThreadSelectedCpuSets(self, nullptr, 0);
  GROUP_AFFINITY ga{};
  ga.Group = cs.group;
  ga.Mask = static_cast<KAFFINITY>(1) << cs.logical_processor_index;
  GROUP_AFFINITY prev{};
  if (!SetThreadGroupAffinity(self, &ga, &prev)) {
    VI_WARN("SetThreadGroupAffinity(group %u, lp %u) failed: %lu", cs.group, cs.logical_processor_index, GetLastError());
    if (!prev_sets_.empty()) set_thread_cpu_sets(prev_sets_);
    prev_sets_.clear();
    return;
  }
  have_prev_ = true;
  prev_group_ = prev.Group;
  prev_mask_ = prev.Mask;
  // The thread is moved off a disallowed processor before SetThreadGroupAffinity returns, but verify explicitly.
  for (int i = 0; i < 1000 && !pinned_; ++i) {
    uint16_t g;
    uint8_t n;
    current_processor(g, n);
    pinned_ = (g == cs.group && n == cs.logical_processor_index);
    if (!pinned_) SwitchToThread();
  }
}

ScopedPin::~ScopedPin() {
  HANDLE self = GetCurrentThread();
  if (have_prev_) {
    GROUP_AFFINITY ga{};
    ga.Group = prev_group_;
    ga.Mask = static_cast<KAFFINITY>(prev_mask_);
    SetThreadGroupAffinity(self, &ga, nullptr);
  }
  if (!prev_sets_.empty()) set_thread_cpu_sets(prev_sets_);
}

// ---- process level -----------------------------------------------------------------------------------------------

bool set_process_power_throttling(NativeHandle process, const ProcessPowerPolicy& p, uint32_t* win32_error) {
  HANDLE h = resolve_process(process);
  PROCESS_POWER_THROTTLING_STATE s{};
  s.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  switch (p.execution_speed) {
    case QosLevel::Default: break;
    case QosLevel::High: s.ControlMask |= PROCESS_POWER_THROTTLING_EXECUTION_SPEED; break;
    case QosLevel::Eco:
      s.ControlMask |= PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
      s.StateMask |= PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
      break;
  }
  switch (p.timer_resolution) {
    case TimerResolutionPolicy::SystemManaged: break;
    case TimerResolutionPolicy::AlwaysHonor: s.ControlMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION; break;
    case TimerResolutionPolicy::AllowIgnore:
      s.ControlMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
      s.StateMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
      break;
  }
  if (SetProcessInformation(h, ProcessPowerThrottling, &s, sizeof s)) return report(true, win32_error);
  // Older OS builds reject IGNORE_TIMER_RESOLUTION (Win11+ only): retry with the execution-speed part alone.
  const DWORD err = GetLastError();
  if (s.ControlMask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION) {
    s.ControlMask &= ~static_cast<ULONG>(PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION);
    s.StateMask &= ~static_cast<ULONG>(PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION);
    if (SetProcessInformation(h, ProcessPowerThrottling, &s, sizeof s)) {
      VI_WARN("ProcessPowerThrottling: IGNORE_TIMER_RESOLUTION unsupported (error %lu); execution speed applied", err);
      return report(true, win32_error);
    }
  }
  SetLastError(err);
  return report(false, win32_error);
}

std::optional<PowerThrottlingState> get_process_power_throttling(NativeHandle process, uint32_t* win32_error) {
  PROCESS_POWER_THROTTLING_STATE s{};
  s.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  if (!report(GetProcessInformation(resolve_process(process), ProcessPowerThrottling, &s, sizeof s) != FALSE,
              win32_error))
    return std::nullopt;
  return PowerThrottlingState{s.Version, s.ControlMask, s.StateMask};
}

bool set_process_power_throttling_state(NativeHandle process, const PowerThrottlingState& st, uint32_t* win32_error) {
  PROCESS_POWER_THROTTLING_STATE s{};
  s.Version = st.version ? st.version : PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  s.ControlMask = st.control_mask;
  s.StateMask = st.state_mask;
  return report(SetProcessInformation(resolve_process(process), ProcessPowerThrottling, &s, sizeof s) != FALSE,
                win32_error);
}

bool set_process_power_policy(const ProcessPowerPolicy& p) { return set_process_power_throttling(nullptr, p); }

std::optional<PowerThrottlingState> get_process_power_throttling() { return get_process_power_throttling(nullptr); }

bool set_process_default_cpu_sets(std::span<const uint32_t> ids, NativeHandle process, uint32_t* win32_error) {
  std::vector<ULONG> v(ids.begin(), ids.end());
  return report(SetProcessDefaultCpuSets(resolve_process(process), v.empty() ? nullptr : v.data(),
                                         static_cast<ULONG>(v.size())) != FALSE,
                win32_error);
}

std::optional<std::vector<uint32_t>> get_process_default_cpu_sets(NativeHandle process, uint32_t* win32_error) {
  HANDLE h = resolve_process(process);
  std::vector<ULONG> v(64);
  for (int attempt = 0; attempt < 4; ++attempt) {
    ULONG needed = 0;
    if (GetProcessDefaultCpuSets(h, v.data(), static_cast<ULONG>(v.size()), &needed)) {
      v.resize(needed);  // 0 = no default CPU sets
      report(true, win32_error);
      return std::vector<uint32_t>(v.begin(), v.end());
    }
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
    v.resize(std::max<size_t>(needed, v.size() * 2));
  }
  report(false, win32_error);
  return std::nullopt;
}

bool set_priority_class(uint32_t priority_class, NativeHandle process, uint32_t* win32_error) {
  return report(SetPriorityClass(resolve_process(process), priority_class) != FALSE, win32_error);
}

std::optional<uint32_t> get_priority_class(NativeHandle process, uint32_t* win32_error) {
  const DWORD c = GetPriorityClass(resolve_process(process));
  if (!report(c != 0, win32_error)) return std::nullopt;
  return static_cast<uint32_t>(c);
}

bool set_process_memory_priority(uint32_t priority, NativeHandle process, uint32_t* win32_error) {
  MEMORY_PRIORITY_INFORMATION mpi{};
  mpi.MemoryPriority = priority;
  return report(SetProcessInformation(resolve_process(process), ProcessMemoryPriority, &mpi, sizeof mpi) != FALSE,
                win32_error);
}

std::optional<uint32_t> get_process_memory_priority(NativeHandle process, uint32_t* win32_error) {
  MEMORY_PRIORITY_INFORMATION mpi{};
  if (!report(GetProcessInformation(resolve_process(process), ProcessMemoryPriority, &mpi, sizeof mpi) != FALSE,
              win32_error))
    return std::nullopt;
  return static_cast<uint32_t>(mpi.MemoryPriority);
}

static_assert(kMemoryPriorityLow == MEMORY_PRIORITY_LOW && kMemoryPriorityNormal == MEMORY_PRIORITY_NORMAL,
              "memory priority constants must match winnt.h");

// ---- precise sleep -----------------------------------------------------------------------------------------------

PreciseSleeper::PreciseSleeper() {
  // High-resolution timers (Win10 1803+) expire close to the requested time without raising the global timer
  // resolution (timeBeginPeriod), so they do not cost system-wide power.
  HANDLE t = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  if (t) {
    high_res_ = true;
  } else {
    t = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
  }
  timer_ = t;
}

PreciseSleeper::~PreciseSleeper() {
  if (timer_) CloseHandle(static_cast<HANDLE>(timer_));
}

int64_t PreciseSleeper::sleep_until_qpc(int64_t deadline, int64_t spin_tail_ns) {
  const int64_t freq = qpc_frequency();
  // A legacy (non high-resolution) timer wakes on the global tick (up to ~15.6 ms late): widen the spin tail.
  const int64_t tail_ns = high_res_ ? std::max<int64_t>(spin_tail_ns, 0) : std::max<int64_t>(spin_tail_ns, 16'000'000);
  const int64_t tail_ticks = static_cast<int64_t>(static_cast<double>(tail_ns) * static_cast<double>(freq) / 1e9);
  int64_t now = qpc_now();
  if (timer_ && deadline - now > tail_ticks) {
    const int64_t wait_ticks = deadline - now - tail_ticks;
    // SetWaitableTimer takes 100 ns units; negative = relative.
    LARGE_INTEGER due;
    due.QuadPart = -std::max<int64_t>(1, static_cast<int64_t>(static_cast<double>(wait_ticks) * 1e7 / static_cast<double>(freq)));
    if (SetWaitableTimer(static_cast<HANDLE>(timer_), &due, 0, nullptr, nullptr, FALSE))
      WaitForSingleObject(static_cast<HANDLE>(timer_), INFINITE);
  }
  // Spin tail: PAUSE keeps the spin cheap for the sibling pipeline and lowers power while polling QPC.
  while ((now = qpc_now()) < deadline) _mm_pause();
  return static_cast<int64_t>(qpc_to_ns(now - deadline));
}

int64_t PreciseSleeper::sleep_ns(int64_t ns, int64_t spin_tail_ns) {
  const int64_t start = qpc_now();
  const int64_t ticks = static_cast<int64_t>(static_cast<double>(std::max<int64_t>(ns, 0)) * static_cast<double>(qpc_frequency()) / 1e9);
  return sleep_until_qpc(start + ticks, spin_tail_ns);
}

namespace {
PreciseSleeper& tls_sleeper() {
  thread_local PreciseSleeper s;
  return s;
}
}  // namespace

int64_t precise_sleep(int64_t ns, int64_t spin_tail_ns) { return tls_sleeper().sleep_ns(ns, spin_tail_ns); }
int64_t precise_sleep_until_qpc(int64_t deadline, int64_t spin_tail_ns) {
  return tls_sleeper().sleep_until_qpc(deadline, spin_tail_ns);
}

}  // namespace vi::runtime
