#pragma once
// Internal boundary between vi_capture (compiled with vi_build_flags) and the vendored PresentMon code (compiled
// with the PresentData.vcxproj settings, _WIN32_WINNT=0x0601). Only std and vi::capture types cross it, so no
// TU outside src/capture/pm_adapter ever includes a PresentData or mc header.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "vi/capture/capture.h"

namespace vi::capture::detail {

// Name of a pid PresentData has no process event for (real-time only; ETL replay reports "<unknown>" like the
// console). Return an empty string when unknown.
using NameLookup = std::function<std::wstring(uint32_t pid)>;

struct EtwCounters {
  bool queried = false;  // false for ETL replay (no controller session) or when ControlTraceW failed
  uint64_t events_lost = 0;
  uint64_t buffers_lost = 0;
  double buffer_fill_pct = 0;
};

class PmSession {
 public:
  PmSession();
  ~PmSession();
  PmSession(const PmSession&) = delete;
  PmSession& operator=(const PmSession&) = delete;

  // Configures PMTraceConsumer from `config` (already normalised) and starts PMTraceSession: StartTraceW +
  // providers for real-time, OpenTraceW for an ETL. Returns the Win32 status (ERROR_SUCCESS = 0).
  uint32_t start(const CaptureConfig& config, const std::wstring& session_name);
  // Thread 1: ProcessTrace on the opened trace. Returns when the ETL ends or after stop().
  uint32_t process_trace();
  // Thread 2: one dequeue pass (process events, present events, metrics). Appends records; returns how many.
  // `seen` (optional) receives, per (pid, swap chain) of a reported process, the largest PresentStartTime among
  // the presents dequeued in this pass, including presents the metrics stage still holds back (look-ahead).
  using SeenStarts = std::map<std::pair<uint32_t, uint64_t>, uint64_t>;
  size_t pump(std::vector<FrameRecord>& out, const NameLookup& lookup, SeenStarts* seen = nullptr);
  // PMTraceConsumer::AddTrackedProcessForFiltering + the output-side target set. Thread-safe.
  void add_target_pid(uint32_t pid);
  // PMTraceSession::Stop (providers disabled, session stopped, trace closed; for an ETL, buffer processing is
  // cancelled). Idempotent and thread-safe against query_etw().
  void stop();
  // ControlTraceW(QUERY) on the live session (real-time only). After stop(): the final counters Stop() read.
  EtwCounters query_etw();
  uint64_t overflowed_presents() const;
  std::unordered_map<uint32_t, std::string> process_names() const;  // UTF-8
  int64_t qpc_frequency() const;
  int64_t start_qpc() const;

  struct State;

 private:
  std::unique_ptr<State> s_;
};

}  // namespace vi::capture::detail
