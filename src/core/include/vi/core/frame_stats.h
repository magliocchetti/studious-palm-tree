#pragma once
// Frame-time statistics shared by the frame pacing harness, capture, refrender and vi_tune.
// (Moved from vi_gpu_ext in Phase 1 wave 0 with identical semantics; vi/gpu_ext/frame_stats.h re-exports it.)
//
// Definitions (stated explicitly because "1% low" has several conventions in the wild):
//   * percentiles use the nearest-rank method on the sorted sample: P(p) = x[ceil(p/100 * n) - 1].
//   * low_1pct_fps  = 1000 / mean(slowest ceil(1%   of n) frame times)   ("average of the worst 1%")
//   * low_01pct_fps = 1000 / mean(slowest ceil(0.1% of n) frame times)
//   * p99_fps / p999_fps = 1000 / P(99) and 1000 / P(99.9)  (the "percentile" convention)
//
// Tail sufficiency: a "low" averages only ceil(p * n) frames, e.g. about 4 frames for the 0.1% low of a
// 60 s run at 60 fps. Reports must call tail_sufficient() and print "insufficient" instead of a number
// when it is false (default minimum: 20 tail frames).
#include <cstddef>
#include <span>

#include "vi/core/json.h"

namespace vi::stats {

struct FrameTimeStats {
  size_t count = 0;
  double min_ms = 0, mean_ms = 0, stddev_ms = 0;
  double p50_ms = 0, p90_ms = 0, p95_ms = 0, p99_ms = 0, p999_ms = 0, max_ms = 0;
  double avg_fps = 0;        // 1000 / mean_ms
  double low_1pct_fps = 0;   // see header comment
  double low_01pct_fps = 0;
  double p99_fps = 0;
  double p999_fps = 0;
};

// Nearest-rank percentile of an ascending-sorted span (p in [0, 100]). Returns 0 for an empty span.
double percentile_sorted(std::span<const double> sorted, double p);

// Non-finite and negative samples are ignored. Returns a zeroed struct for an empty input.
FrameTimeStats compute_frame_time_stats(std::span<const double> frame_ms);

json::Value to_json(const FrameTimeStats& s);

// Number of frames a "pct % low" averages for n valid samples: ceil(pct/100 * n) clamped to [1, n]
// (0 when n == 0). pct is a percentage: 1.0 for the 1% low, 0.1 for the 0.1% low.
size_t tail_count(size_t n, double pct);
// True when that tail holds at least min_tail frames.
bool tail_sufficient(size_t n, double pct, size_t min_tail = 20);

}  // namespace vi::stats
