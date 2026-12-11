// Frame-time statistics (exact, synthetic data) + a short real frame pacing run checked for plausibility
// only: structural invariants, never performance thresholds (the machine is shared while testing).
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "json_query.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/gpu_ext/d3d12_context.h"
#include "vi/gpu_ext/frame_pacing.h"
#include "vi/gpu_ext/frame_stats.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::test_gpu_ext;
using vi::gpu_ext::compute_frame_time_stats;

namespace {
bool approx(double a, double b, double tol = 1e-9) { return std::fabs(a - b) <= tol * std::max(1.0, std::fabs(b)); }
}  // namespace

VI_TEST(frame_stats_known_distribution) {
  // 990 frames at 16 ms + 10 hitches at 33 ms (shuffled order must not matter).
  std::vector<double> v;
  for (int i = 0; i < 1000; ++i) v.push_back(i % 100 == 37 ? 33.0 : 16.0);
  const auto s = compute_frame_time_stats(v);
  VI_CHECK_EQ(s.count, size_t{1000});
  VI_CHECK(approx(s.min_ms, 16.0));
  VI_CHECK(approx(s.max_ms, 33.0));
  VI_CHECK(approx(s.mean_ms, (990 * 16.0 + 10 * 33.0) / 1000.0));
  VI_CHECK(approx(s.p50_ms, 16.0));
  VI_CHECK(approx(s.p99_ms, 16.0));   // nearest rank 990 -> still a 16 ms frame
  VI_CHECK(approx(s.p999_ms, 33.0));  // nearest rank 999
  VI_CHECK(approx(s.low_1pct_fps, 1000.0 / 33.0));   // worst 10 frames are all 33 ms
  VI_CHECK(approx(s.low_01pct_fps, 1000.0 / 33.0));  // worst 1 frame
  VI_CHECK(approx(s.avg_fps, 1000.0 / s.mean_ms));
  VI_CHECK(approx(s.p99_fps, 1000.0 / 16.0));
}

VI_TEST(frame_stats_percentiles_nearest_rank) {
  std::vector<double> v;
  for (int i = 1; i <= 100; ++i) v.push_back(static_cast<double>(101 - i));  // 100..1, unsorted input
  const auto s = compute_frame_time_stats(v);
  VI_CHECK(approx(s.p50_ms, 50.0));
  VI_CHECK(approx(s.p90_ms, 90.0));
  VI_CHECK(approx(s.p95_ms, 95.0));
  VI_CHECK(approx(s.p99_ms, 99.0));
  VI_CHECK(approx(s.p999_ms, 100.0));
  VI_CHECK(approx(s.low_1pct_fps, 1000.0 / 100.0));  // ceil(1% of 100) = 1 frame: the 100 ms one
  VI_CHECK(approx(s.stddev_ms, std::sqrt((100.0 * 100.0 - 1.0) / 12.0)));  // population sd of 1..100
}

VI_TEST(frame_stats_edge_cases) {
  const auto empty = compute_frame_time_stats({});
  VI_CHECK_EQ(empty.count, size_t{0});
  VI_CHECK_EQ(empty.avg_fps, 0.0);
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const std::vector<double> v = {nan, -1.0, 10.0, std::numeric_limits<double>::infinity()};
  const auto s = compute_frame_time_stats(v);  // only the 10 ms sample is valid
  VI_CHECK_EQ(s.count, size_t{1});
  VI_CHECK(approx(s.p50_ms, 10.0) && approx(s.p999_ms, 10.0) && approx(s.low_01pct_fps, 100.0));
}

VI_TEST(frame_pacing_short_run_plausibility) {
  vi::gpu_ext::FramePacingConfig cfg;
  cfg.vsync_frames = 120;
  cfg.uncapped_frames = 120;
  cfg.warmup_frames = 10;
  const vi::json::Value r = vi::gpu_ext::run_frame_pacing(cfg);
  std::printf("---- run_frame_pacing ----\n%s\n", r.dump(2).c_str());
  if (!flag(r, {"ok"})) {
    const std::string err = as_str(at(r, {"error"})).value_or("");
    if (err.rfind("D3D12 device", 0) == 0) VI_SKIP("no D3D12 device: " + err);
    if (err.find("CreateWindowExW") != std::string::npos || err.find("RegisterClassExW") != std::string::npos)
      VI_SKIP("no interactive desktop for a window: " + err);
    ::vi::test::report_failure(__FILE__, __LINE__, "frame pacing run failed: " + err);
    throw ::vi::test::Failure{};
  }
  VI_CHECK(at(r, {"tearing_supported"}) != nullptr);
  VI_CHECK_EQ(as_str(at(r, {"swapchain", "swap_effect"})).value_or(""), std::string("DXGI_SWAP_EFFECT_FLIP_DISCARD"));
  VI_CHECK_EQ(num(r, {"swapchain", "buffer_count"}), 3.0);
  VI_CHECK_EQ(num(r, {"swapchain", "max_frame_latency"}), 1.0);
  const bool tearing = flag(r, {"tearing_supported"});
  VI_CHECK_EQ(flag(r, {"swapchain", "allow_tearing_flag"}), tearing);

  const auto* phases = as_array(at(r, {"phases"}));
  VI_REQUIRE(phases);
  VI_REQUIRE(phases->size() == 2);
  for (const auto& p : *phases) {
    const std::string name = as_str(p.find("name")).value_or("?");
    VI_CHECK_EQ(as_num(p.find("measured_frames")).value_or(0), 120.0);
    const auto* st = p.find("cpu_frame_interval_ms");
    VI_REQUIRE(st);
    const double mn = num(*st, {"min_ms"}), p50 = num(*st, {"p50_ms"}), p95 = num(*st, {"p95_ms"}),
                 p99 = num(*st, {"p99_ms"}), p999 = num(*st, {"p999_ms"}), mx = num(*st, {"max_ms"}),
                 mean = num(*st, {"mean_ms"}), avg = num(*st, {"avg_fps"}), low1 = num(*st, {"low_1pct_fps"}),
                 low01 = num(*st, {"low_01pct_fps"});
    VI_CHECK_EQ(num(*st, {"count"}), 120.0);
    VI_CHECK(mn > 0.0);
    VI_CHECK(mn <= p50 && p50 <= p95 && p95 <= p99 && p99 <= p999 && p999 <= mx);
    VI_CHECK(mn <= mean && mean <= mx);
    VI_CHECK(approx(avg * mean, 1000.0, 1e-6));
    VI_CHECK(low01 <= low1 + 1e-9 && low1 <= avg + 1e-9);  // worst-k means are >= the overall mean
    VI_CHECK(mx < 2000.0);  // a single interval of seconds would mean the loop stalled, not "slow"
    const double occluded = as_num(p.find("occluded_presents")).value_or(0);
    // Structural, not a perf threshold: every wait follows a Present, so the 1 s waitable timeout can only
    // fire on a hung/occluded presentation path. This also covers the phase boundary: a phase that started
    // with a wait on an empty frame-latency semaphore would stall for the full timeout.
    if (occluded == 0) VI_CHECK_EQ(num(p, {"waitable_timeouts"}), 0.0);
    VI_INFO("phase %-16s p50 %.3f ms p99 %.3f ms max %.3f ms avg %.1f fps 1%%low %.1f fps occluded=%.0f", name.c_str(),
            p50, p99, mx, avg, low1, occluded);
    const bool have_stats = as_bool(at(p, {"dxgi_frame_statistics", "available"})).value_or(false);
    VI_CHECK(at(p, {"dxgi_frame_statistics", "available"}) != nullptr);
    if (name == "vsync") {
      // Advisory only (load-dependent): with vsync the cadence should sit near the display mode period.
      const double hz = num(r, {"display", "refresh_hz"}, 0);
      if (hz > 0 && occluded == 0 && p50 < 0.5 * (1000.0 / hz))
        VI_WARN("vsync phase p50 %.3f ms is far below the %.0f Hz refresh period (presentation not throttled?)", p50,
                hz);
      // Invariant, not a threshold: at sync interval 1 every newly displayed frame consumes >= 1 vblank.
      const double presents = num(p, {"dxgi_frame_statistics", "presents_elapsed"}, 0);
      if (have_stats && presents > 0)
        VI_CHECK(num(p, {"dxgi_frame_statistics", "vblanks_elapsed"}, 0) >= presents);
      VI_CHECK(at(p, {"dxgi_frame_statistics", "display_interval_ms", "count"}) != nullptr);  // stats object
    } else {
      // SyncQPCTime deltas are not per-frame display intervals at sync interval 0: must not be reported.
      const auto* di = at(p, {"dxgi_frame_statistics", "display_interval_ms"});
      VI_CHECK(di != nullptr && !di->is_object());
    }
  }
  VI_CHECK_EQ(as_str(phases->at(0).find("name")).value_or(""), std::string("vsync"));
  VI_CHECK_EQ(as_num(phases->at(1).find("sync_interval")).value_or(-1), 0.0);
  VI_CHECK_EQ(vi::gpu_ext::d3d12_debug_error_count(), 0u);  // only non-zero with VI_GPU_EXT_D3D12_DEBUG=1
}
