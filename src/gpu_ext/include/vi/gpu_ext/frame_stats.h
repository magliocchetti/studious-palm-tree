#pragma once
// Frame-time statistics shared by the frame pacing harness and any benchmark that reports frame times.
//
// Definitions (stated explicitly because "1% low" has several conventions in the wild):
//   * percentiles use the nearest-rank method on the sorted sample: P(p) = x[ceil(p/100 * n) - 1].
//   * low_1pct_fps  = 1000 / mean(slowest ceil(1%   of n) frame times)   ("average of the worst 1%")
//   * low_01pct_fps = 1000 / mean(slowest ceil(0.1% of n) frame times)
//   * p99_fps / p999_fps = 1000 / P(99) and 1000 / P(99.9)  (the "percentile" convention)
#include <cstddef>
#include <span>

#include "vi/core/json.h"

namespace vi::gpu_ext {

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

}  // namespace vi::gpu_ext
