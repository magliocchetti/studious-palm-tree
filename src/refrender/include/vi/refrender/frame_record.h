#pragma once
// Ground truth of the reference renderer: one FrameRecord per measured frame, written as frames_inproc.csv.
//
// All qpc_* values are raw QueryPerformanceCounter ticks of this process (summary.json carries qpc_frequency).
// gpu_*_qpc are D3D12 timestamps mapped to QPC with the queue's GetTimestampFrequency/GetClockCalibration
// (recalibrated every 600 frames; both samples logged in summary.json). The dxgi_* values come from
// IDXGISwapChain::GetFrameStatistics right after this frame's Present (empty in headless runs and when the call
// failed: dxgi_stats_hr then holds the HRESULT, e.g. DXGI_ERROR_FRAME_STATISTICS_DISJOINT). xell_* are filled by
// a latency hook that reports them (empty otherwise). pso_misses is the cumulative PSO-cache miss count of the
// run up to and including this frame.
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace vi::refrender {

struct XellTimes {
  uint32_t frame_id = 0;
  uint64_t sim_start_ns = 0, sim_end_ns = 0;
  uint64_t render_submit_start_ns = 0, render_submit_end_ns = 0;
  uint64_t present_start_ns = 0, present_end_ns = 0;
};

struct FrameRecord {
  uint32_t frame_id = 0;
  int64_t qpc_frame_start = 0;
  int64_t qpc_sim_begin = 0, qpc_sim_end = 0;
  int64_t qpc_submit_begin = 0, qpc_submit_end = 0;
  int64_t qpc_present_begin = 0, qpc_present_end = 0;
  std::optional<int64_t> gpu_begin_qpc, gpu_end_qpc;
  // DXGI_FRAME_STATISTICS after this frame's Present (nullopt: headless, or the call failed).
  std::optional<uint32_t> dxgi_present_count, dxgi_present_refresh_count, dxgi_sync_refresh_count;
  std::optional<int64_t> dxgi_sync_qpc;
  std::optional<int32_t> dxgi_stats_hr;     // HRESULT of GetFrameStatistics (nullopt: not called)
  std::optional<uint32_t> last_present_count;
  std::optional<int32_t> present_hr;        // HRESULT returned by Present (nullopt: headless)
  uint32_t fg_frames_presented = 0;         // frames put on screen by this present (1 without frame generation)
  std::optional<XellTimes> xell;
  std::string upscaler;
  uint64_t pso_misses = 0;
};

// Measured records plus the frame id of records[0] (records are contiguous in frame id).
struct FrameRecordView {
  std::span<FrameRecord> records;
  uint32_t first_frame_id = 0;
  FrameRecord* find(uint32_t frame_id) const {
    if (frame_id < first_frame_id) return nullptr;
    const uint64_t i = static_cast<uint64_t>(frame_id) - first_frame_id;
    return i < records.size() ? &records[i] : nullptr;
  }
};

// Column names of frames_inproc.csv, in order.
const std::vector<std::string>& frame_csv_columns();

// CSV text (header + one row per record). Absent optional values are written as empty fields; HRESULTs as
// 0xXXXXXXXX.
std::string frames_to_csv(std::span<const FrameRecord> records);

}  // namespace vi::refrender
