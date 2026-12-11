#pragma once
// Frame-time statistics from vi_core (vi/core/frame_stats.h, namespace vi::stats; definitions and semantics
// documented there), re-exported as vi::gpu_ext::*. Unqualified to_json(FrameTimeStats) inside vi::gpu_ext
// resolves through these using-declarations and through ADL.
#include "vi/core/frame_stats.h"

namespace vi::gpu_ext {

using ::vi::stats::compute_frame_time_stats;
using ::vi::stats::FrameTimeStats;
using ::vi::stats::percentile_sorted;
using ::vi::stats::to_json;

}  // namespace vi::gpu_ext
