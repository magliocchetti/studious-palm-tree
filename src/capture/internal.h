#pragma once
// vi_capture internals shared by capture.cpp, sessions.cpp and process_names.cpp (not installed, not public;
// tests/unit/capture includes it for the pure drain criterion).
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vi::capture::detail {

// Process-wide registry of the ETW session names this process started and has not stopped yet:
// stop_stale_sessions never stops one of them.
bool register_session_name(const std::wstring& name);  // false if already registered
void unregister_session_name(const std::wstring& name);
bool session_name_owned(std::wstring_view name);

// Toolhelp32 process snapshot (TH32CS_SNAPPROCESS). No process handle is ever opened: anti-cheat-safe.
struct ProcessEntry {
  uint32_t pid = 0;
  uint32_t parent_pid = 0;
  std::wstring exe;  // image file name (no directory)
};
std::optional<std::vector<ProcessEntry>> snapshot_processes();

// ---- stop(drain_until_qpc) criterion ------------------------------------------------------------------------
using StreamKey = std::pair<uint32_t, uint64_t>;  // (pid, swap chain address)
struct StreamProgress {
  uint64_t last_seen_start = 0;     // largest PresentStartTime PresentData has handed out (dequeued) for the stream
  uint64_t last_emitted_start = 0;  // largest PresentStartTime of a FrameRecord produced for the stream
};
// True when a draining stop may end before its deadline: every stream either
//   * produced a record whose PresentStartTime >= boundary: PresentData dequeues each swap chain's presents in
//     PresentStartTime order (PresentMonTraceConsumer.hpp:369-370) and UnifiedSwapChain releases them in that
//     order (blocked not-displayed presents wait behind the pending displayed one), so every earlier present of
//     the stream has been reported; or
//   * had no dequeued present within deferral_ticks before the boundary (an idle or closed swap chain: a
//     displayed present waiting for its successor cannot be completed by waiting).
// An empty map is never complete: nothing was seen yet, so the deadline decides.
bool drain_complete(const std::map<StreamKey, StreamProgress>& streams, uint64_t boundary, uint64_t deferral_ticks);

}  // namespace vi::capture::detail
