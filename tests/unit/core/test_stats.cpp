// vi::stats (moved from vi_gpu_ext in Phase 1 wave 0): results must be bit-identical to the pre-move
// implementation, and tail_sufficient() must flip exactly at its boundaries.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "vi/core/frame_stats.h"
#include "vi/core/test.h"

// The Phase 0 implementation from src/gpu_ext/frame_stats.cpp at commit 4a35df7 (our own code; statements copied
// verbatim, comments trimmed, namespace renamed), kept as the reference the moved code must reproduce bit for bit.
namespace legacy {

struct FrameTimeStats {
  size_t count = 0;
  double min_ms = 0, mean_ms = 0, stddev_ms = 0;
  double p50_ms = 0, p90_ms = 0, p95_ms = 0, p99_ms = 0, p999_ms = 0, max_ms = 0;
  double avg_fps = 0;
  double low_1pct_fps = 0;
  double low_01pct_fps = 0;
  double p99_fps = 0;
  double p999_fps = 0;
};

double percentile_sorted(std::span<const double> sorted, double p) {
  if (sorted.empty()) return 0.0;
  p = std::clamp(p, 0.0, 100.0);
  const double rank = std::ceil(p * static_cast<double>(sorted.size()) / 100.0 - 1e-9);
  const size_t idx = rank < 1.0 ? 0 : std::min(sorted.size() - 1, static_cast<size_t>(rank) - 1);
  return sorted[idx];
}

static double mean_of_slowest(std::span<const double> sorted, double fraction) {
  if (sorted.empty()) return 0.0;
  const size_t k = std::clamp<size_t>(static_cast<size_t>(std::ceil(fraction * static_cast<double>(sorted.size()) - 1e-9)),
                                      1, sorted.size());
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

}  // namespace legacy

namespace {

bool same(double a, double b) { return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b); }

void expect_identical(const std::vector<double>& in, const char* name) {
  const vi::stats::FrameTimeStats n = vi::stats::compute_frame_time_stats(in);
  const legacy::FrameTimeStats o = legacy::compute_frame_time_stats(in);
  const bool ok = n.count == o.count && same(n.min_ms, o.min_ms) && same(n.mean_ms, o.mean_ms) &&
                  same(n.stddev_ms, o.stddev_ms) && same(n.p50_ms, o.p50_ms) && same(n.p90_ms, o.p90_ms) &&
                  same(n.p95_ms, o.p95_ms) && same(n.p99_ms, o.p99_ms) && same(n.p999_ms, o.p999_ms) &&
                  same(n.max_ms, o.max_ms) && same(n.avg_fps, o.avg_fps) && same(n.low_1pct_fps, o.low_1pct_fps) &&
                  same(n.low_01pct_fps, o.low_01pct_fps) && same(n.p99_fps, o.p99_fps) &&
                  same(n.p999_fps, o.p999_fps);
  if (!ok) ::vi::test::report_failure(__FILE__, __LINE__, std::string("stats differ from the pre-move code: ") + name);
  for (double p : {0.0, 1.0, 50.0, 99.9, 100.0}) {
    std::vector<double> sorted(in);
    std::erase_if(sorted, [](double x) { return !std::isfinite(x) || x < 0.0; });
    std::sort(sorted.begin(), sorted.end());
    VI_CHECK(same(vi::stats::percentile_sorted(sorted, p), legacy::percentile_sorted(sorted, p)));
  }
  // JSON keys and order are unchanged too.
  const std::string js = vi::stats::to_json(n).dump(0);
  VI_CHECK(js.rfind("{\"count\":", 0) == 0);
  VI_CHECK(js.find("\"low_01pct_fps\"") != std::string::npos && js.find("\"p999_fps\"") != std::string::npos);
}

}  // namespace

VI_TEST(stats_identical_to_pre_move_implementation) {
  // 1: 990 x 16 ms + 10 hitches at 33 ms.
  std::vector<double> f1;
  for (int i = 0; i < 1000; ++i) f1.push_back(i % 100 == 37 ? 33.0 : 16.0);
  // 2: 100..1, unsorted.
  std::vector<double> f2;
  for (int i = 1; i <= 100; ++i) f2.push_back(static_cast<double>(101 - i));
  // 3: invalid samples mixed in.
  const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
  const std::vector<double> f3 = {nan, -1.0, 10.0, inf, 12.5, -inf, 0.0, 11.25};
  // 4: empty.
  const std::vector<double> f4;
  // 5: 10007 deterministic pseudo-random frame times in [5, 50) ms.
  std::vector<double> f5;
  uint64_t x = 0x9E3779B97F4A7C15ull;
  for (int i = 0; i < 10007; ++i) {
    x = x * 6364136223846793005ull + 1442695040888963407ull;
    f5.push_back(5.0 + 45.0 * static_cast<double>(x >> 11) / 9007199254740992.0);
  }
  expect_identical(f1, "16/33 ms pattern");
  expect_identical(f2, "1..100 reversed");
  expect_identical(f3, "invalid samples");
  expect_identical(f4, "empty");
  expect_identical(f5, "10007 pseudo-random");
}

VI_TEST(stats_tail_count_and_sufficiency_boundaries) {
  using vi::stats::tail_count;
  using vi::stats::tail_sufficient;
  VI_CHECK_EQ(tail_count(0, 1.0), size_t{0});
  VI_CHECK_EQ(tail_count(1, 1.0), size_t{1});    // clamped to at least one frame
  VI_CHECK_EQ(tail_count(100, 1.0), size_t{1});
  VI_CHECK_EQ(tail_count(101, 1.0), size_t{2});
  VI_CHECK_EQ(tail_count(2000, 1.0), size_t{20});
  VI_CHECK_EQ(tail_count(1000, 0.1), size_t{1});
  VI_CHECK_EQ(tail_count(20000, 0.1), size_t{20});
  VI_CHECK_EQ(tail_count(50, 100.0), size_t{50});
  VI_CHECK_EQ(tail_count(50, 250.0), size_t{50});  // pct clamped to 100
  VI_CHECK_EQ(tail_count(5000, std::numeric_limits<double>::quiet_NaN()), size_t{1});  // NaN -> minimal tail
  VI_CHECK(!tail_sufficient(5000, std::numeric_limits<double>::quiet_NaN()));

  // 1% low: ceil(n/100) >= 20  <=>  n > 1900.
  VI_CHECK(!tail_sufficient(1900, 1.0));
  VI_CHECK(tail_sufficient(1901, 1.0));
  VI_CHECK(tail_sufficient(2000, 1.0));
  // 0.1% low: ceil(n/1000) >= 20  <=>  n > 19000 (about 5.3 min at 60 fps).
  VI_CHECK(!tail_sufficient(19000, 0.1));
  VI_CHECK(tail_sufficient(19001, 0.1));
  VI_CHECK(tail_sufficient(20000, 0.1));
  // Custom minimum.
  VI_CHECK(!tail_sufficient(900, 1.0, 10));
  VI_CHECK(tail_sufficient(901, 1.0, 10));
  VI_CHECK(!tail_sufficient(0, 1.0, 0));  // nothing to report from an empty run

  // tail_count is exactly the number of frames the reported lows average.
  std::vector<double> v;
  for (int i = 0; i < 3000; ++i) v.push_back(static_cast<double>(i % 97) + 1.0);
  const auto s = vi::stats::compute_frame_time_stats(v);
  std::vector<double> sorted(v);
  std::sort(sorted.begin(), sorted.end());
  for (const auto& [pct, low] : {std::pair{1.0, s.low_1pct_fps}, std::pair{0.1, s.low_01pct_fps}}) {
    const size_t k = tail_count(sorted.size(), pct);
    double sum = 0;
    for (size_t i = sorted.size() - k; i < sorted.size(); ++i) sum += sorted[i];
    VI_CHECK(same(low, 1000.0 / (sum / static_cast<double>(k))));
  }
}
