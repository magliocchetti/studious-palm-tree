#pragma once
// Frame pacing harness: a real Win32 window + flip-model swap chain (FLIP_DISCARD, 3 buffers,
// frame-latency waitable object with SetMaximumFrameLatency, ALLOW_TEARING when DXGI reports support),
// rendering only a per-frame clear, so the measured cadence is the presentation path itself
// (DWM / independent flip / driver queueing), not rendering cost.
//
// Two phases: sync interval 1 (vsync) and sync interval 0 (+ DXGI_PRESENT_ALLOW_TEARING when supported).
// Per frame the harness records the CPU frame interval (QPC delta between consecutive returns from the
// frame-latency waitable object, i.e. the cadence the application sees) and, when available,
// DXGI_FRAME_STATISTICS (PresentCount / PresentRefreshCount / SyncQPCTime) for display-side intervals
// (vsync phase only; at sync interval 0 "display_interval_ms" is null because SyncQPCTime is a vblank
// timestamp shared by many presents, not a per-frame flip time).
//
// Note: windowed sync-interval-0 presents only tear when the swap chain is promoted to independent
// flip (borderless window covering the output); otherwise DWM composes at the refresh rate and the
// app-side rate is simply unthrottled. The JSON reports what was requested, not what DWM decided.
#include <d3d12.h>

#include <cstdint>

#include "vi/core/json.h"

namespace vi::gpu_ext {

struct FramePacingConfig {
  uint32_t width = 1280;
  uint32_t height = 800;
  uint32_t vsync_frames = 600;      // measured frames, sync interval 1
  uint32_t uncapped_frames = 600;   // measured frames, sync interval 0 (+ tearing if supported)
  uint32_t warmup_frames = 30;      // per phase, excluded from statistics
  uint32_t max_frame_latency = 1;   // IDXGISwapChain2::SetMaximumFrameLatency
  bool allow_tearing = true;        // use ALLOW_TEARING when CheckFeatureSupport reports it
  // false: borderless window centred on the primary monitor, shown without activation (does not steal
  // focus). true: placed beyond the right edge of the virtual desktop; DWM may then treat it as
  // occluded, which the result reports via "occluded_presents".
  bool offscreen = false;
  ID3D12Device* device = nullptr;   // optional; a private device is created when null
};

// Returns {"ok", "config", "adapter"?, "display", "tearing_supported", "swapchain", "phases": [...]}.
// On failure "ok" is false and "error" explains which step failed (e.g. no interactive desktop).
json::Value run_frame_pacing(const FramePacingConfig& cfg = {});

}  // namespace vi::gpu_ext
