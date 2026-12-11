// Per-run scoring on synthetic frame records with hand-computed answers (vi::stats definitions in frame_stats.h:
// nearest-rank percentiles, "average of the worst p %" lows). Correctness only.
#include <cmath>
#include <vector>

#include "vi/core/test.h"
#include "vi/tune/inproc_frames.h"
#include "vi/tune/scoring.h"

using namespace vi;
using namespace vi::tune;

namespace {

constexpr uint64_t kFreq = 10'000'000;  // synthetic QPC ticks per second

bool near(double a, double b, double tol = 1e-9) { return std::fabs(a - b) <= tol * std::max(1.0, std::fabs(b)); }

// App frames with the given intervals (ms), one present every interval; display follows the same cadence unless
// `display_ms` is given.
std::vector<capture::FrameRecord> frames(const std::vector<double>& app_ms, const std::vector<double>& display_ms = {}) {
  std::vector<capture::FrameRecord> out;
  uint64_t t = 1000 * kFreq;
  for (size_t i = 0; i < app_ms.size(); ++i) {
    t += static_cast<uint64_t>(std::llround(app_ms[i] * kFreq / 1000.0));
    capture::FrameRecord r;
    r.process_id = 7;
    r.is_app_frame = true;
    r.frame_type = "Application";
    r.present_start_qpc = r.time_in_qpc = t;
    r.ms_between_app_start = app_ms[i];
    r.ms_between_presents = app_ms[i];
    r.ms_gpu_busy = 1.0;
    r.ms_cpu_busy = 1.0;
    r.ms_cpu_wait = 0.0;
    r.displayed = true;
    r.screen_qpc = t + kFreq / 100;
    r.ms_between_display_change = display_ms.empty() ? app_ms[i] : display_ms[i % display_ms.size()];
    r.ms_display_latency = 20.0 + static_cast<double>(i % 10);
    out.push_back(r);
  }
  return out;
}

RunScore score(const std::vector<capture::FrameRecord>& recs, double vblank = std::nan(""), bool fg = false,
               const telemetry::WindowSummary* t = nullptr) {
  ScoreInput in;
  in.records = recs;
  in.qpc_begin = 0;
  in.qpc_end = UINT64_MAX;
  in.vblank_ms = vblank;
  in.fg_requested = fg;
  in.telemetry = t;
  return score_run(in);
}

}  // namespace

VI_TEST(scoring_lows_p99_and_tail_sufficiency) {
  // 1980 frames at 10 ms + 20 at 30 ms (n = 2000).
  std::vector<double> ms(1980, 10.0);
  ms.insert(ms.end(), 20, 30.0);
  const RunScore s = score(frames(ms));
  VI_CHECK_EQ(s.app_frames, 2000u);
  // mean = (1980*10 + 20*30) / 2000 = 10.2 ms -> 98.0392... fps
  VI_CHECK(near(s.app.mean_ms, 10.2));
  VI_CHECK(near(s.app.avg_fps, 1000.0 / 10.2));
  // 1 % low: ceil(0.01 * 2000) = 20 slowest frames, all 30 ms -> 33.333 fps; exactly 20 tail frames = sufficient.
  VI_CHECK_EQ(s.app_low_1pct.tail_frames, 20u);
  VI_CHECK(s.app_low_1pct.sufficient);
  VI_CHECK(near(s.app_low_1pct.fps, 1000.0 / 30.0));
  // 0.1 % low averages ceil(2) = 2 frames: insufficient (needs >= 20).
  VI_CHECK_EQ(s.app_low_01pct.tail_frames, 2u);
  VI_CHECK(!s.app_low_01pct.sufficient);
  // Nearest rank: P99 = x[ceil(0.99*2000)-1] = x[1979] = 10 ms; P99.9 = x[1997] = 30 ms.
  VI_CHECK(near(s.app.p99_ms, 10.0));
  VI_CHECK(near(s.app.p999_ms, 30.0));
  // Below 2000 frames the 1 % low becomes insufficient: 1999 frames still give ceil(19.99) = 20, 1900 give 19 < 20.
  std::vector<double> small(1900, 10.0);
  const RunScore s2 = score(frames(small));
  VI_CHECK_EQ(s2.app_low_1pct.tail_frames, 19u);
  VI_CHECK(!s2.app_low_1pct.sufficient);
  const ObjectiveValue ov = objective_value(s2, Objective::Smoothness);
  VI_CHECK(!ov.defined);
  VI_CHECK(objective_value(s, Objective::Smoothness).defined);
  VI_CHECK(near(objective_value(s, Objective::Smoothness).raw, 1000.0 / 30.0));
  // Quantile grid: 101 points, monotone.
  VI_REQUIRE(s.app_quantiles_ms.size() == 101u);
  VI_CHECK(near(s.app_quantiles_ms[0], 10.0) && near(s.app_quantiles_ms[100], 30.0));
}

VI_TEST(scoring_hitch_rate_dropped_latency) {
  // Display: 100 intervals at 16.6667 ms and 5 at 33.3333 ms -> median 16.6667, hitch threshold 25 ms -> 5 / 105.
  std::vector<double> app(105, 16.6667);
  std::vector<double> disp(100, 16.6667);
  disp.insert(disp.end(), 5, 33.3333);
  auto recs = frames(app, disp);
  recs[3].dropped = true;
  recs[9].dropped = true;
  const RunScore s = score(recs);
  VI_CHECK_EQ(s.hitches, 5u);
  VI_CHECK(near(s.hitch_rate, 5.0 / 105.0));
  VI_CHECK(near(s.dropped_pct, 100.0 * 2.0 / 105.0));
  // Display latency 20..29 ms repeating: sorted, 105 samples. P50 = x[ceil(52.5)-1] = x[52]; P99 = x[ceil(103.95)-1] = x[103].
  // Counts per value: 20..24 appear 11 times (i % 10 for i < 105), 25..29 appear 10 times.
  // x[52]: 20(0-10) 21(11-21) 22(22-32) 23(33-43) 24(44-54) -> 24.  x[103]: 29 occupies 95..104 -> 29.
  VI_CHECK(near(s.display_latency_p50_ms, 24.0));
  VI_CHECK(near(s.display_latency_p99_ms, 29.0));
  VI_CHECK(objective_value(s, Objective::Latency).defined);
  VI_CHECK(near(objective_value(s, Objective::Latency).oriented, -29.0));  // lower is better
}

VI_TEST(scoring_bound_classes_including_fg_and_vsync) {
  auto mk = [](double app_ms, double gpu, double cpu, double wait, double display_ms) {
    std::vector<double> app(50, app_ms);
    auto recs = frames(app, {display_ms});
    for (auto& r : recs) {
      r.ms_gpu_busy = gpu;
      r.ms_cpu_busy = cpu;
      r.ms_cpu_wait = wait;
    }
    return recs;
  };
  // GPU-bound: GPU busy 19 of a 20 ms app interval (>= 0.9 x).
  VI_CHECK(score(mk(20, 19, 5, 0, 20)).bound_class == "gpu_bound");
  // Frame generation doubles the displayed rate (10 ms display intervals) but the app cadence stays 20 ms: the class
  // still comes from APP cadence, so it is GPU-bound, not mislabelled by the halved display interval.
  VI_CHECK(score(mk(20, 19, 5, 0, 10)).bound_class == "gpu_bound");
  // CPU-bound.
  VI_CHECK(score(mk(20, 10, 18.5, 0, 20)).bound_class == "cpu_bound");
  // Vsync at 60 Hz pins the app interval at 16.67 ms; the app waits 9 ms (>= 0.5 x) -> sync_limited.
  VI_CHECK(score(mk(16.6667, 5, 6, 9, 16.6667)).bound_class == "sync_limited");
  // Nothing dominant -> mixed.
  VI_CHECK(score(mk(20, 10, 10, 2, 20)).bound_class == "mixed");
  // No app frames -> unknown.
  VI_CHECK(score({}).bound_class == "unknown");
  // In-process records have no CPU busy / wait (NaN): only gpu_bound or mixed are possible.
  auto inproc = mk(20, 10, std::nan(""), std::nan(""), 20);
  VI_CHECK(score(inproc).bound_class == "mixed");
}

VI_TEST(scoring_cadence_lock_fg_and_efficiency) {
  // 30 fps lock on a 60 Hz panel (Decision E): intervals should be 2 vblanks (33.33 ms).
  const double vb = 1000.0 / 60.0;
  std::vector<double> app(40, 2 * vb);
  std::vector<double> disp(36, 2 * vb);
  disp.push_back(vb);       // 1 vblank: off by 1 vblank > 0.5 -> error
  disp.push_back(3 * vb);   // 3 vblanks: error
  disp.push_back(2.4 * vb); // within +-0.5 vblank of 2: fine
  disp.push_back(1.6 * vb); // within: fine
  const RunScore s = score(frames(app, disp), vb);
  VI_CHECK(near(s.cadence_error_frac, 2.0 / 40.0));
  VI_CHECK(near(objective_value(s, Objective::CadenceLock).raw, 0.05));
  // FG requested but no Intel XeSS-FG frame type: fg_unverified.
  VI_CHECK(score(frames(app), vb, true).fg_unverified);
  auto fg = frames(app);
  fg[5].frame_type = std::string(kFrameTypeIntelFg);
  fg[5].is_app_frame = false;
  const RunScore sfg = score(fg, vb, true);
  VI_CHECK_EQ(sfg.fg_frames, 1u);
  VI_CHECK(!sfg.fg_unverified);
  VI_CHECK_EQ(sfg.frame_types.at(std::string(kFrameTypeIntelFg)), 1u);
  // Efficiency = app fps per PKG watt; joules per app frame from the window's PKG energy.
  telemetry::WindowSummary t;
  t.pkg.avg_w = 15.0;
  t.pkg.energy_j = 30.0;
  std::vector<double> ten(100, 10.0);
  const RunScore se = score(frames(ten), vb, false, &t);
  VI_CHECK(near(objective_value(se, Objective::Efficiency).raw, 100.0 / 15.0));
  VI_CHECK(near(se.joules_per_app_frame, 30.0 / 100.0));
}

VI_TEST(scoring_window_and_stream_selection) {
  std::vector<double> ms(10, 10.0);
  auto recs = frames(ms);
  ScoreInput in;
  in.records = recs;
  in.qpc_begin = recs[3].present_start_qpc;
  in.qpc_end = recs[7].present_start_qpc;  // half-open: frames 3, 4, 5, 6
  const RunScore s = score_run(in);
  VI_CHECK_EQ(s.app_frames, 4u);
  // Stream selection: the (pid, swap chain) with most app frames among the target pids.
  auto other = frames(std::vector<double>(3, 5.0));
  for (auto& r : other) r.process_id = 9;
  std::vector<capture::FrameRecord> all = recs;
  all.insert(all.end(), other.begin(), other.end());
  const std::vector<uint32_t> pids7{7};
  VI_CHECK_EQ(select_target_stream(all, pids7).size(), 10u);
  const std::vector<uint32_t> pids9{9};
  VI_CHECK_EQ(select_target_stream(all, pids9).size(), 3u);
  VI_CHECK(near(vblank_from_refresh_hz(60), 1000.0 / 60.0));
}

VI_TEST(scoring_inproc_frames_parser) {
  // Three rows; QPC at 10 MHz. frame_start deltas 100000 / 200000 ticks = 10 / 20 ms; GPU 5 ms; sync refresh +2 per
  // 333334 ticks -> vblank 16.6667 ms; pso_misses cumulative 7 (startup + warmup compiles), 9, 10.
  const std::string csv =
      "frame_id,qpc_frame_start,qpc_present_begin,qpc_present_end,gpu_begin_qpc,gpu_end_qpc,dxgi_sync_refresh_count,"
      "dxgi_sync_qpc,pso_misses\n"
      "10,1000000,1050000,1052000,1010000,1060000,100,5000000,7\n"
      "11,1100000,1150000,1151000,1110000,1160000,102,5333334,9\n"
      "12,1300000,1350000,1351000,,,104,5666668,10\n";
  auto f = parse_inproc_frames(csv, 10'000'000, 42);
  VI_REQUIRE(f.has_value());
  VI_CHECK_EQ(f->rows, 3u);
  VI_REQUIRE(f->records.size() == 3u);
  VI_CHECK(std::isnan(f->records[0].ms_between_app_start));
  VI_CHECK(near(f->records[1].ms_between_app_start, 10.0));
  VI_CHECK(near(f->records[2].ms_between_app_start, 20.0));
  VI_CHECK(near(f->records[0].ms_gpu_busy, 5.0));
  VI_CHECK(std::isnan(f->records[2].ms_gpu_busy));  // no GPU timestamps
  VI_CHECK(std::isnan(f->records[1].ms_cpu_busy));  // in-process runs carry no CPU busy
  // The first measured row is the counter's baseline: the 7 compiles before it are outside the window.
  VI_CHECK_EQ(f->records[0].pso_compile_count, 0u);
  VI_CHECK_EQ(f->records[1].pso_compile_count, 2u);
  VI_CHECK_EQ(f->records[2].pso_compile_count, 1u);
  ScoreInput si;
  si.records = f->records;
  si.qpc_begin = 0;
  si.qpc_end = UINT64_MAX;
  VI_CHECK_EQ(score_run(si).pso_compiles, 3u);
  VI_CHECK(f->records[0].process_id == 42 && f->records[0].is_app_frame);
  VI_CHECK(near(f->vblank_ms, 16.66670, 1e-6));
  VI_CHECK(!parse_inproc_frames("frame_id,qpc_frame_start\n1,2\n", 10'000'000, 1).has_value());  // missing columns
  VI_CHECK(!parse_inproc_frames(csv, 0, 1).has_value());
}
