// GPU timestamps mapped to QPC: over 120 frames every frame has begin < end, GPU intervals do not overlap in
// submission order, and the GPU never starts a frame before the CPU began submitting it. Also checks the CPU-side
// ordering of the per-frame QPC stamps and that clock calibrations are logged.
#include <cstdint>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;

VI_TEST(gpu_intervals_ordered_and_after_submit) {
  ensure_test_data_dir();
  const RunResult r = run_or_skip(headless_options(light_settings(), 120));
  VI_REQUIRE(r.exit_code == kExitOk);
  VI_REQUIRE(r.records.size() == 120);
  uint32_t bad_order = 0, overlap = 0, before_submit = 0, missing = 0;
  for (size_t i = 0; i < r.records.size(); ++i) {
    const FrameRecord& f = r.records[i];
    VI_CHECK_EQ(f.frame_id, static_cast<uint32_t>(i));
    if (!f.gpu_begin_qpc || !f.gpu_end_qpc) {
      ++missing;
      continue;
    }
    if (!(*f.gpu_begin_qpc < *f.gpu_end_qpc)) ++bad_order;
    if (*f.gpu_begin_qpc < f.qpc_submit_begin) ++before_submit;
    if (i > 0 && r.records[i - 1].gpu_end_qpc && *r.records[i - 1].gpu_end_qpc > *f.gpu_begin_qpc) ++overlap;
    // CPU-side stamps are ordered within the frame.
    VI_CHECK(f.qpc_frame_start <= f.qpc_sim_begin && f.qpc_sim_begin <= f.qpc_sim_end &&
             f.qpc_sim_end <= f.qpc_submit_begin && f.qpc_submit_begin <= f.qpc_submit_end &&
             f.qpc_submit_end <= f.qpc_present_begin && f.qpc_present_begin <= f.qpc_present_end);
  }
  if (missing || bad_order || overlap || before_submit)
    std::printf("  missing=%u begin>=end=%u overlap=%u before_submit=%u\n", missing, bad_order, overlap, before_submit);
  VI_CHECK_EQ(missing, 0u);
  VI_CHECK_EQ(bad_order, 0u);
  VI_CHECK_EQ(overlap, 0u);
  VI_CHECK_EQ(before_submit, 0u);

  const vi::json::Value* clock = r.summary.find("clock");
  VI_REQUIRE(clock);
  const vi::json::Value* cals = clock->find("calibrations");
  VI_REQUIRE(cals && cals->as_array() && !cals->as_array()->empty());
  VI_CHECK((*cals->as_array())[0].find("valid")->as_bool().value_or(false));
  VI_CHECK(clock->find("gpu_timestamp_frequency")->as_uint64().value_or(0) > 0);
}

VI_TEST(recalibrates_every_600_frames) {
  ensure_test_data_dir();
  Settings s = light_settings();
  s.set("object_count", 200);
  s.set("particle_count", 1000);
  const RunResult r = run_or_skip(headless_options(s, 1201, 64, 40));
  VI_REQUIRE(r.exit_code == kExitOk);
  const vi::json::Value* cals = r.summary.find("clock")->find("calibrations");
  VI_REQUIRE(cals && cals->as_array());
  VI_CHECK_EQ(cals->as_array()->size(), size_t{3});  // frames 0, 600, 1200
  if (cals->as_array()->size() == 3) {
    VI_CHECK_EQ((*cals->as_array())[1].find("frame")->as_uint64().value_or(0), uint64_t{600});
    VI_CHECK_EQ((*cals->as_array())[2].find("frame")->as_uint64().value_or(0), uint64_t{1200});
  }
  for (const FrameRecord& f : r.records) VI_CHECK(f.gpu_begin_qpc && f.gpu_end_qpc && *f.gpu_begin_qpc < *f.gpu_end_qpc);
}
