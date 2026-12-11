// xell=on: a headless run drives xellSleep and all six markers with the core frame ids (headless runs have no Present,
// so the core delivers PRESENT_START/END where a windowed run presents: the XeLL guide requires every marker every
// frame); the frame reports XeLL returns (xellGetFramesReports) carry only frame ids the renderer submitted, in
// increasing order, and land in the xell_* columns of the matching records with all six phases in order. With
// frame_cap_hz set, the cap goes to XeLL (xellSetSleepMode minimumIntervalUs) instead of the core's own limiter, as the
// guide's checklist requires when low-latency mode is on. Exits 77 only when libxell.dll or a D3D12 device is missing.
#include <cstdint>
#include <string>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/json_read.h"
#include "vi/refrender/feature.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;
using vi::json::Value;

VI_TEST(reports_are_submitted_ids_in_order) {
  const FeatureRegistration* reg = find_feature(FeatureKind::LatencyHook, "on");
  if (!reg) VI_SKIP("xell is not registered (built without the XeSS SDK headers)");
  if (const FeatureAvailability a = reg->availability(); !a.available) VI_SKIP(a.reason);
  VI_CHECK_EQ(reg->name, std::string("xell"));

  ensure_test_data_dir();
  Settings s = light_settings();
  s.set("xell", "on");
  RunOptions o = headless_options(s, 120);
  o.warmup_frames = 8;
  const RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  VI_REQUIRE(r.records.size() == 120);

  const Value& hook = *r.summary.find("features")->find("latency_hook");
  VI_CHECK_EQ(*hook.find("name")->as_string(), std::string("xell"));
  const Value& state = *hook.find("state");
  VI_CHECK(state.find("low_latency_mode")->as_bool().value_or(false));
  VI_CHECK_EQ(state.find("report_ids_unknown")->as_uint64().value_or(1), uint64_t{0});
  VI_CHECK_EQ(state.find("report_order_violations")->as_uint64().value_or(1), uint64_t{0});

  uint64_t reported = 0;
  for (const FrameRecord& f : r.records) {
    if (!f.xell) continue;
    ++reported;
    VI_CHECK_EQ(f.xell->frame_id, f.frame_id);
    VI_CHECK(f.xell->sim_start_ns > 0);
    VI_CHECK(f.xell->sim_start_ns <= f.xell->sim_end_ns);
    VI_CHECK(f.xell->sim_end_ns <= f.xell->render_submit_start_ns);
    VI_CHECK(f.xell->render_submit_start_ns <= f.xell->render_submit_end_ns);
    VI_CHECK(f.xell->present_start_ns > 0);  // headless: delivered by the core where a windowed run presents
    VI_CHECK(f.xell->render_submit_end_ns <= f.xell->present_start_ns);
    VI_CHECK(f.xell->present_start_ns <= f.xell->present_end_ns);
  }
  std::printf("  %llu of %zu measured frames carry an XeLL report\n", static_cast<unsigned long long>(reported),
              r.records.size());
  VI_CHECK(reported > 0);
  VI_CHECK_EQ(reported, state.find("frames_reported")->as_uint64().value_or(0));
}

VI_TEST(frame_cap_goes_through_xell_sleep_mode) {
  const FeatureRegistration* reg = find_feature(FeatureKind::LatencyHook, "on");
  if (!reg) VI_SKIP("xell is not registered (built without the XeSS SDK headers)");
  if (const FeatureAvailability a = reg->availability(); !a.available) VI_SKIP(a.reason);

  ensure_test_data_dir();
  Settings s = light_settings();
  s.set("xell", "on");
  s.set("frame_cap_hz", 120);
  RunOptions o = headless_options(s, 16);
  const RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  const Value& state = *r.summary.find("features")->find("latency_hook")->find("state");
  VI_CHECK(state.find("low_latency_mode")->as_bool().value_or(false));
  VI_CHECK_EQ(state.find("minimum_interval_us")->as_uint64().value_or(0), uint64_t{8333});  // round(1e6 / 120)
}
