#pragma once
// In-process capture: the stand-in renderer's ground truth <run_dir>/frames_inproc.csv (refrender_core contract,
// docs/PHASE1_DESIGN.md "refrender_core" GROUND TRUTH) turned into vi::capture::FrameRecord rows so the same scoring
// applies. In-process runs have only app-cadence and GPU metrics (design (g)): CPU busy / wait and every display
// metric stay NaN, and every row is an application frame.
//   MsBetweenAppStart   = delta of qpc_frame_start      MsBetweenPresents = delta of qpc_present_begin
//   MsInPresentAPI      = qpc_present_end - qpc_present_begin
//   MsGPUBusy / GPUTime = gpu_end_qpc - gpu_begin_qpc (D3D12 timestamps already mapped to QPC by the renderer)
//   PsoCompileCount     = delta of the cumulative pso_misses (0 for the first measured row: its cumulative value
//                         holds the startup / warmup compiles, which lie outside the measurement window)
// The vblank period is the median of delta(dxgi_sync_qpc) / delta(dxgi_sync_refresh_count) over consecutive rows
// with both deltas positive (DXGI SyncQPCTime; never DWM timing).
#include <cstdint>
#include <expected>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "vi/capture/capture.h"

namespace vi::tune {

inline constexpr std::string_view kInprocFramesFile = "frames_inproc.csv";

struct InprocFrames {
  std::vector<capture::FrameRecord> records;
  double vblank_ms = std::numeric_limits<double>::quiet_NaN();
  size_t rows = 0;
};

std::expected<InprocFrames, std::string> parse_inproc_frames(std::string_view csv_text, int64_t qpc_frequency,
                                                             uint32_t pid);

}  // namespace vi::tune
