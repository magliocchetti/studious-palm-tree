#pragma once
// Process launch for vi_tune: direct launch of titles WITHOUT kernel anti-cheat (the in-tree stand-in renderer, test
// children) and platform-URI launch for everything else.
//
// ELEVATION: both functions refuse when the caller's token is elevated (TokenElevation) unless
// LaunchPolicy::allow_elevated_launch is set; vi_tune never sets it. Reason: an elevated ShellExecuteExW of a store
// URI starts the platform client, and therefore the game, elevated when the client is not already running. A failed
// elevation probe also refuses (fail closed).
//
// launch_direct (non-anti-cheat only):
//   1. a job object whose ONLY limit is JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE (clean teardown; no affinity, priority or
//      breakaway limits), attached at creation through PROC_THREAD_ATTRIBUTE_JOB_LIST;
//   2. CreateProcessW(CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT); optional std handles are passed through
//      PROC_THREAD_ATTRIBUTE_HANDLE_LIST so the child inherits exactly those handles and nothing else;
//   3. the pre-resume knobs are applied (journaled) on the creation handle, then ResumeThread;
//   4. the creation handle is DuplicateHandle'd down to the T1 mask and every full-access handle is closed.
// launch_uri: ShellExecuteExW with SEE_MASK_NOASYNC and without SEE_MASK_NOCLOSEPROCESS, so no process handle is
// ever obtained for an anti-cheat title.
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

#include "vi/core/win.h"
#include "vi/procctl/procctl.h"

namespace vi::procctl {

// TokenElevation of the current process token (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY)).
std::expected<bool, Error> token_is_elevated();

using ElevationProbe = std::function<std::expected<bool, Error>()>;

struct ShellLaunchRequest {
  std::wstring verb;  // L"open"
  std::wstring uri;
  uint32_t mask = 0;  // SHELLEXECUTEINFOW::fMask actually used
};
// Test seam: replaces ShellExecuteExW (so tests never start a real URI handler).
using ShellExecuteHook = std::function<std::expected<void, Error>(const ShellLaunchRequest&)>;

struct LaunchPolicy {
  bool kernel_anti_cheat = false;      // manifest flag: launch_direct refuses when set
  bool allow_elevated_launch = false;  // vi_tune never sets this
  ElevationProbe elevation_probe;      // empty = token_is_elevated (tests inject a fake)
  UndoJournal* journal = nullptr;      // required by launch_direct when pre-resume knobs are requested
  // Optional child std handles (duplicated as inheritable copies; the caller keeps ownership of the originals).
  NativeHandle std_input = nullptr;
  NativeHandle std_output = nullptr;
  NativeHandle std_error = nullptr;
  bool create_no_window = false;       // CREATE_NO_WINDOW (console children only)
  ShellExecuteHook shell_execute;      // empty = ShellExecuteExW
};

struct LaunchedProcess {
  ProcessIdentity identity;
  UniqueHandle process;  // T1 only: PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE
  UniqueHandle job;      // KILL_ON_JOB_CLOSE: closing it terminates the child
  KnobResult knobs;      // pre-resume knob outcome (empty when none were requested)
};

std::expected<LaunchedProcess, Error> launch_direct(const std::filesystem::path& exe, std::wstring_view args,
                                                    const std::filesystem::path& cwd, const KnobRequest& pre_resume,
                                                    const LaunchPolicy& policy);

// `uri` must be an RFC 3986 absolute URI ("scheme:...") whose scheme is not "file".
std::expected<void, Error> launch_uri(std::wstring_view uri, const LaunchPolicy& policy);

}  // namespace vi::procctl
