#pragma once
// FrameRecord utilities: the PresentMon-compatible CSV, measurement-window helpers and the run summary.
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vi/capture/capture.h"
#include "vi/core/json.h"

namespace vi::capture {

// Column names of the CSV for this configuration: exactly PresentMon v2.6.1's default (non --v1/--v2) header
// with --qpc_time and the same per-flag column omissions (PresentMon/CsvOutput.cpp WriteCsvHeader), followed,
// when `extended` is true, by the extra FrameRecord fields (FrameId, AppFrameId, Displayed, Dropped,
// IsAppFrame, ScreenQPC, PsoCompileCount, MsDisplayLatency, MsDisplayedTime).
std::vector<std::string> frame_csv_header(const CaptureConfig& config, bool extended = true);

// CSV text (RFC 4180 via vi::csv): numbers in shortest round-trip form, NaN as NA, SwapChainAddress as 0x%llX,
// AllowsTearing as 0/1 like the console. `bom` prepends a UTF-8 byte order mark (PresentMon writes one).
std::string write_frames_csv(std::span<const FrameRecord> records, const CaptureConfig& config, bool extended = true,
                             bool bom = true);

// ---- measurement windows ---------------------------------------------------------------------------------
// App cadence: application frames (is_app_frame) whose PresentStartTime is in [qpc_begin, qpc_end); the value is
// MsBetweenAppStart, or MsBetweenPresents for a record whose MsBetweenAppStart is not a positive number.
// Display cadence: displayed records whose screen QPC is in [qpc_begin, qpc_end); the value is
// MsBetweenDisplayChange. Non-finite and non-positive values are skipped.
std::vector<double> app_cadence_ms(std::span<const FrameRecord> records, uint64_t qpc_begin, uint64_t qpc_end);
std::vector<double> display_cadence_ms(std::span<const FrameRecord> records, uint64_t qpc_begin, uint64_t qpc_end);

// Records of one (process, swap chain) stream, in order.
std::vector<FrameRecord> select_stream(std::span<const FrameRecord> records, uint32_t pid, uint64_t swap_chain);

// ---- summary ----------------------------------------------------------------------------------------------
struct SummaryContext {
  Health health;
  PrivilegeReport privilege;
  std::string source;  // "etl" or "realtime"
  uint64_t qpc_begin = 0;               // window (0 / UINT64_MAX: everything)
  uint64_t qpc_end = UINT64_MAX;
};
// summary.json: per (pid, swap chain) stream, ordered by frame count (largest first): vi::stats over app cadence
// and display cadence with tail-sufficiency flags (1% and 0.1% lows, >= 20 tail frames), dropped %, display
// latency p50/p99, MsCPUBusy / MsGPUBusy medians and FrameType counts; plus health, privilege and the
// PresentMon commit.
json::Value summarize(std::span<const FrameRecord> records, const SummaryContext& context);

}  // namespace vi::capture
