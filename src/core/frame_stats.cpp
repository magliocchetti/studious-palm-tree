#include "vi/core/frame_stats.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace vi::stats {

double percentile_sorted(std::span<const double> sorted, double p) {
  if (sorted.empty()) return 0.0;
  p = std::clamp(p, 0.0, 100.0);
  // p * n first, minus a tiny epsilon: keeps exact ranks exact (e.g. 99.9% of 1000 -> 999, not 1000
  // because 99.9/100 rounds up in binary floating point).
  const double rank = std::ceil(p * static_cast<double>(sorted.size()) / 100.0 - 1e-9);
  const size_t idx = rank < 1.0 ? 0 : std::min(sorted.size() - 1, static_cast<size_t>(rank) - 1);
  return sorted[idx];
}

// ceil(fraction * n) clamped to [1, n]; the -1e-9 keeps exact products exact (same trick as above).
static size_t slowest_count(size_t n, double fraction) {
  return std::clamp<size_t>(static_cast<size_t>(std::ceil(fraction * static_cast<double>(n) - 1e-9)), 1, n);
}

static double mean_of_slowest(std::span<const double> sorted, double fraction) {
  if (sorted.empty()) return 0.0;
  const size_t k = slowest_count(sorted.size(), fraction);
  double sum = 0;
  for (size_t i = sorted.size() - k; i < sorted.size(); ++i) sum += sorted[i];
  return sum / static_cast<double>(k);
}

FrameTimeStats compute_frame_time_stats(std::span<const double> frame_ms) {
  std::vector<double> v;
  v.reserve(frame_ms.size());
  for (double x : frame_ms)
    if (std::isfinite(x) && x >= 0.0) v.push_back(x);
  FrameTimeStats s;
  if (v.empty()) return s;
  std::sort(v.begin(), v.end());
  s.count = v.size();
  double sum = 0;
  for (double x : v) sum += x;
  s.mean_ms = sum / static_cast<double>(v.size());
  double var = 0;
  for (double x : v) var += (x - s.mean_ms) * (x - s.mean_ms);
  s.stddev_ms = std::sqrt(var / static_cast<double>(v.size()));
  s.min_ms = v.front();
  s.max_ms = v.back();
  s.p50_ms = percentile_sorted(v, 50.0);
  s.p90_ms = percentile_sorted(v, 90.0);
  s.p95_ms = percentile_sorted(v, 95.0);
  s.p99_ms = percentile_sorted(v, 99.0);
  s.p999_ms = percentile_sorted(v, 99.9);
  auto fps = [](double ms) { return ms > 0.0 ? 1000.0 / ms : 0.0; };
  s.avg_fps = fps(s.mean_ms);
  s.low_1pct_fps = fps(mean_of_slowest(v, 0.01));
  s.low_01pct_fps = fps(mean_of_slowest(v, 0.001));
  s.p99_fps = fps(s.p99_ms);
  s.p999_fps = fps(s.p999_ms);
  return s;
}

json::Value to_json(const FrameTimeStats& s) {
  json::Value v;
  v["count"] = static_cast<uint64_t>(s.count);
  v["min_ms"] = s.min_ms;
  v["mean_ms"] = s.mean_ms;
  v["stddev_ms"] = s.stddev_ms;
  v["p50_ms"] = s.p50_ms;
  v["p90_ms"] = s.p90_ms;
  v["p95_ms"] = s.p95_ms;
  v["p99_ms"] = s.p99_ms;
  v["p999_ms"] = s.p999_ms;
  v["max_ms"] = s.max_ms;
  v["avg_fps"] = s.avg_fps;
  v["low_1pct_fps"] = s.low_1pct_fps;
  v["low_01pct_fps"] = s.low_01pct_fps;
  v["p99_fps"] = s.p99_fps;
  v["p999_fps"] = s.p999_fps;
  return v;
}

size_t tail_count(size_t n, double pct) {
  if (n == 0) return 0;
  if (std::isnan(pct)) pct = 0.0;  // std::clamp passes NaN through, and a NaN -> size_t cast is undefined
  return slowest_count(n, std::clamp(pct, 0.0, 100.0) / 100.0);
}

bool tail_sufficient(size_t n, double pct, size_t min_tail) { return n > 0 && tail_count(n, pct) >= min_tail; }

}  // namespace vi::stats
