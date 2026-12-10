// Fixed work, not fixed time: --bench-frames N gives exactly N measured rows (frame ids contiguous after the
// warmup) whatever the frame cap; --bench-loops L gives L x path_frames rows; --max-seconds is only a safety timeout
// (exit_reason "timeout"). Correctness only: no timing value is asserted.
#include <limits>
#include <string>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/fs.h"
#include "vi/core/json_read.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;

namespace {

Settings tiny() {
  Settings s = light_settings();
  s.set("object_count", 300);
  s.set("particle_count", 2000);
  s.set("shading_iterations", 0);
  s.set("cpu_sim_iterations", 50);
  return s;
}

void check_contiguous(const RunResult& r, uint64_t warmup, uint64_t n) {
  VI_REQUIRE(r.records.size() == n);
  for (size_t i = 0; i < r.records.size(); ++i) VI_CHECK_EQ(r.records[i].frame_id, static_cast<uint32_t>(warmup + i));
  VI_CHECK_EQ(r.frames_rendered, warmup + n);
  VI_CHECK_EQ(r.summary.find("frames")->find("measured")->as_uint64().value_or(0), n);
}

}  // namespace

VI_TEST(bench_frames_exact_whatever_the_cap) {
  ensure_test_data_dir();
  for (int cap : {0, 240}) {
    Settings s = tiny();
    s.set("frame_cap_hz", cap);
    RunOptions o = headless_options(s, 300, 160, 100);
    o.warmup_frames = 10;
    const RunResult r = run_or_skip(o);
    VI_REQUIRE(r.exit_code == kExitOk);
    VI_CHECK_EQ(r.exit_reason, std::string("completed"));
    check_contiguous(r, 10, 300);
  }
}

VI_TEST(bench_loops_cover_whole_paths) {
  ensure_test_data_dir();
  Settings s = tiny();
  s.set("path_frames", 600);
  RunOptions o = headless_options(s, 0, 160, 100);
  o.bench_loops = 1;
  const RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  check_contiguous(r, 0, 600);
  VI_CHECK_EQ(r.summary.find("frames")->find("loops_covered")->as_double().value_or(0), 1.0);
}

VI_TEST(max_seconds_is_a_timeout_only) {
  ensure_test_data_dir();
  RunOptions o = headless_options(tiny(), 1000000, 160, 100);
  o.max_seconds = 0.5;
  const RunResult r = run_or_skip(o);
  VI_CHECK_EQ(r.exit_code, kExitOk);
  VI_CHECK_EQ(r.exit_reason, std::string("timeout"));
  VI_CHECK(r.records.size() < 1000000);
  VI_CHECK_EQ(r.frames_rendered, static_cast<uint64_t>(r.records.size()));
}

VI_TEST(outputs_written_and_headless_needs_a_count) {
  const std::filesystem::path data = ensure_test_data_dir();
  const std::filesystem::path out = data / "fixed_work_out";
  std::error_code ec;
  std::filesystem::remove_all(out, ec);
  RunOptions o = headless_options(tiny(), 20, 160, 100);
  o.out_dir = out;
  o.headless_out = out / "last.ppm";
  const RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  auto csv = vi::fs::read_file(out / "frames_inproc.csv");
  VI_REQUIRE(csv.has_value());
  size_t lines = 0;
  for (char c : *csv) lines += c == '\n';
  VI_CHECK_EQ(lines, size_t{21});  // header + 20 rows
  auto summary = vi::fs::read_file(out / "summary.json");
  VI_REQUIRE(summary.has_value());
  VI_CHECK(vi::json::parse(*summary).has_value());
  auto ppm = vi::fs::read_file(out / "last.ppm");
  VI_REQUIRE(ppm.has_value());
  VI_CHECK(ppm->rfind("P6\n160 100\n255\n", 0) == 0);
  VI_CHECK_EQ(ppm->size(), std::string("P6\n160 100\n255\n").size() + size_t{160} * 100 * 3);
  std::filesystem::remove_all(out, ec);

  RunOptions none = headless_options(tiny(), 0);
  const RunResult u = run(none);
  VI_CHECK_EQ(u.exit_code, kExitUsage);
}

// Out-of-range fixed-work options are usage errors before any GPU work. (An unbounded max_seconds used to overflow
// the QPC tick conversion and "time out" before the first frame.)
VI_TEST(out_of_range_run_options_are_usage_errors) {
  ensure_test_data_dir();
  auto code = [](RunOptions o) { return run(o).exit_code; };
  RunOptions o = headless_options(tiny(), 10, 64, 40);
  o.max_seconds = std::numeric_limits<double>::infinity();
  VI_CHECK_EQ(code(o), kExitUsage);
  o.max_seconds = std::numeric_limits<double>::quiet_NaN();
  VI_CHECK_EQ(code(o), kExitUsage);
  o.max_seconds = kMaxRunSeconds * 2;
  VI_CHECK_EQ(code(o), kExitUsage);
  o.max_seconds = -1;
  VI_CHECK_EQ(code(o), kExitUsage);
  RunOptions f = headless_options(tiny(), kMaxBenchFrames + 1, 64, 40);
  VI_CHECK_EQ(code(f), kExitUsage);
  RunOptions l = headless_options(tiny(), 0, 64, 40);
  l.bench_loops = kMaxBenchLoops + 1;
  VI_CHECK_EQ(code(l), kExitUsage);
  RunOptions both = headless_options(tiny(), 10, 64, 40);
  both.bench_loops = 1;
  VI_CHECK_EQ(code(both), kExitUsage);
  // The largest timeout is still a real run: frames are rendered, nothing times out.
  RunOptions ok = headless_options(tiny(), 3, 64, 40);
  ok.max_seconds = kMaxRunSeconds;
  const RunResult r = run_or_skip(ok);
  VI_CHECK_EQ(r.exit_code, kExitOk);
  VI_CHECK_EQ(r.exit_reason, std::string("completed"));
  VI_CHECK_EQ(r.frames_rendered, uint64_t{3});
}
