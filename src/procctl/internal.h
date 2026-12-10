#pragma once
// Private helpers shared by the vi_procctl translation units.
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "vi/core/json.h"
#include "vi/core/win.h"
#include "vi/procctl/procctl.h"

namespace vi::procctl::detail {

inline uint64_t filetime_u64(const FILETIME& ft) {
  return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

Error make_error(Errc code, uint32_t win32, std::string message);
// Maps ERROR_ACCESS_DENIED -> access_denied; anything else -> win32. `what` names the failing call.
Error from_win32(uint32_t err, std::string_view what);

// THE single OpenProcess call site of vi_procctl: the mask is always access_mask(tier). No identity check. A PID that
// names no process (ERROR_INVALID_PARAMETER from OpenProcess) -> not_found.
std::expected<UniqueHandle, Error> open_pid(uint32_t pid, Tier tier);
std::expected<uint64_t, Error> create_time_of(HANDLE process);
std::wstring image_path_of(HANDLE process, uint32_t* win32_error);
// Verifies `id.create_time` through `process`. pid_reused on mismatch, not_found when the process already exited.
Error verify_identity(HANDLE process, const ProcessIdentity& id);
bool process_exited(HANDLE process);  // WaitForSingleObject(process, 0) == WAIT_OBJECT_0 (needs SYNCHRONIZE)

std::wstring file_name_of(std::wstring_view path);
bool iequals(std::wstring_view a, std::wstring_view b);       // ordinal, case-insensitive
bool istarts_with(std::wstring_view s, std::wstring_view prefix);
std::wstring strip_exe(std::wstring_view name);               // "x.exe" -> "x" (case-insensitive suffix)

// Reads every ProcessState field through `process` (needs PROCESS_QUERY_LIMITED_INFORMATION).
ProcessState read_state(HANDLE process);

// Writes every field that is set in `target`. Per-field Win32 errors (0 = ok / not requested).
struct StateWrite {
  uint32_t priority_class_error = 0;
  uint32_t default_cpu_sets_error = 0;
  uint32_t power_throttling_error = 0;
  uint32_t memory_priority_error = 0;
  bool ok() const {
    return !priority_class_error && !default_cpu_sets_error && !power_throttling_error && !memory_priority_error;
  }
};
StateWrite write_state(HANDLE process, const ProcessState& target);

// The lowest tier that can write every field set in `s` (T2 for CPU sets only, otherwise T3; T0 when empty).
Tier required_tier(const ProcessState& s);
bool state_empty(const ProcessState& s);
// Copies from `full` only the fields that are set in `mask`.
ProcessState project(const ProcessState& full, const ProcessState& mask);

// "before" document of a "process_state" journal record.
json::Value journal_before(const ProcessIdentity& id, Tier max_tier, const ProcessState& before_subset);

// QoS / timer-resolution names of a throttling state (for achieved values).
std::string qos_name(const runtime::PowerThrottlingState& s);
std::string timer_name(const runtime::PowerThrottlingState& s);

}  // namespace vi::procctl::detail
