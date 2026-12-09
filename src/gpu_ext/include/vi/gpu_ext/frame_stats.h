#pragma once
// Frame-time statistics now live in vi_core (vi/core/frame_stats.h, namespace vi::stats; definitions and
// semantics documented there). These using-declarations keep the Phase 0 spelling vi::gpu_ext::* working;
// unqualified to_json(FrameTimeStats) inside vi::gpu_ext resolves through them and through ADL.
#include "vi/core/frame_stats.h"

namespace vi::gpu_ext {

using ::vi::stats::compute_frame_time_stats;
using ::vi::stats::FrameTimeStats;
using ::vi::stats::percentile_sorted;
using ::vi::stats::to_json;

}  // namespace vi::gpu_ext
