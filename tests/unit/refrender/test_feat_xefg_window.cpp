// frame_gen=on (XeSS-FG proxy swap chain) with xell=on: 240 windowed frames. Every present reports its status
// (xefgSwapChainGetLastPresentStatus) with framesPresented >= 1, DXGI's last present count (forwarded by the proxy,
// generated frames included) rises by at least the number of application frames, and frames are really generated.
// frame_gen=on with xell=off is rejected as invalid settings (exit 4). A last case runs all four SDK-backed features
// together with legacy barriers.
// The windows are small, shown without activation (they never steal focus) and live a few seconds; the windowed cases
// need the interactive desktop and skip (exit 77) without it, as when an SDK DLL or a D3D12 device is missing.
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

namespace {

void require(FeatureKind kind, const char* value) {
  const FeatureRegistration* r = find_feature(kind, value);
  if (!r) VI_SKIP(std::string(setting_key(kind)) + "=" + value + " is not registered (built without the XeSS SDK)");
  if (const FeatureAvailability a = r->availability(); !a.available) VI_SKIP(a.reason);
}

}  // namespace

VI_TEST(frame_gen_without_xell_is_invalid_settings) {
  require(FeatureKind::PresentPath, "on");
  ensure_test_data_dir();
  Settings s = light_settings();
  s.set("frame_gen", "on");  // xell stays at its default, off
  const RunResult r = run(headless_options(s, 1));
  VI_CHECK_EQ(r.exit_code, kExitSettingsInvalid);
  VI_CHECK(r.error.find("requires xell=on") != std::string::npos);
  auto exe = run_refrender_exe(L"--set frame_gen=on --headless 1");
  VI_REQUIRE(exe.has_value());
  VI_CHECK_EQ(exe->exit_code, static_cast<DWORD>(kExitSettingsInvalid));
}

VI_TEST(window_240_frames_with_frame_generation) {
  require(FeatureKind::PresentPath, "on");
  require(FeatureKind::LatencyHook, "on");
  if (!interactive_desktop()) VI_SKIP("no interactive desktop (locked or non-interactive session)");
  ensure_test_data_dir();
  Settings s = light_settings();
  s.set("output_mode", "windowed");
  s.set("width", 640);
  s.set("height", 400);
  s.set("vsync", 0);
  s.set("frame_gen", "on");
  s.set("xell", "on");
  RunOptions o;
  o.settings = s;
  o.mode = RunMode::Windowed;
  o.bench_frames = 240;
  o.activate_window = false;
  o.max_seconds = 120;  // safety net only
  const RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  VI_REQUIRE(r.records.size() == 240);

  const Value& path = *r.summary.find("features")->find("present_path");
  VI_CHECK_EQ(*path.find("name")->as_string(), std::string("xefg"));
  const Value& state = *path.find("state");
  VI_CHECK_EQ(state.find("presents")->as_uint64().value_or(0), uint64_t{240});
  VI_CHECK_EQ(state.find("frame_gen_errors")->as_uint64().value_or(1), uint64_t{0});

  uint64_t presented = 0, with_generated = 0;
  for (const FrameRecord& f : r.records) {
    VI_REQUIRE(f.present_hr.has_value());
    VI_CHECK(*f.present_hr >= 0);  // S_OK or DXGI_STATUS_OCCLUDED
    VI_CHECK(f.fg_frames_presented >= 1);
    presented += f.fg_frames_presented;
    with_generated += f.fg_frames_presented > 1;
  }
  VI_CHECK_EQ(presented, state.find("frames_presented")->as_uint64().value_or(0));
  std::printf("  %llu frames presented for 240 application frames; %llu presents carried generated frames\n",
              static_cast<unsigned long long>(presented), static_cast<unsigned long long>(with_generated));
  VI_CHECK(with_generated > 0);

  const FrameRecord& first = r.records.front();
  const FrameRecord& last = r.records.back();
  VI_REQUIRE(first.last_present_count && last.last_present_count);
  const uint64_t rise = *last.last_present_count - *first.last_present_count;
  std::printf("  DXGI last present count rose by %llu over %zu application frames\n",
              static_cast<unsigned long long>(rise), r.records.size() - 1);
  VI_CHECK(rise >= r.records.size() - 1);
}

// Every SDK-backed feature at once, with the other barrier model: XeSS-SR jitter and upscaling feed XeSS-FG while the
// DirectStorage streamer runs, and every feature reports a clean state.
VI_TEST(all_features_together_legacy_barriers) {
  require(FeatureKind::PresentPath, "on");
  require(FeatureKind::LatencyHook, "on");
  require(FeatureKind::Upscaler, "xess_sr");
  require(FeatureKind::Streamer, "on");
  if (!interactive_desktop()) VI_SKIP("no interactive desktop (locked or non-interactive session)");
  ensure_test_data_dir();
  Settings s = light_settings();
  s.set("output_mode", "windowed");
  s.set("width", 640);
  s.set("height", 400);
  s.set("vsync", 0);
  s.set("barriers", "legacy");
  s.set("upscaler", "xess_sr");
  s.set("frame_gen", "on");
  s.set("xell", "on");
  s.set("streaming", "on");
  s.set("stream_mb_per_s", 500);
  RunOptions o;
  o.settings = s;
  o.mode = RunMode::Windowed;
  o.bench_frames = 60;
  o.activate_window = false;
  o.max_seconds = 120;  // safety net only
  const RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  VI_REQUIRE(r.records.size() == 60);
  const Value& features = *r.summary.find("features");
  VI_CHECK_EQ(features.find("upscaler")->find("state")->find("executes")->as_uint64().value_or(0), uint64_t{60});
  VI_CHECK_EQ(features.find("present_path")->find("state")->find("frame_gen_errors")->as_uint64().value_or(1),
              uint64_t{0});
  const Value& stream = *features.find("streamer")->find("state");
  VI_CHECK(stream.find("error")->is_null());
  VI_CHECK_EQ(stream.find("verified_bytes")->as_uint64().value_or(0),
              stream.find("requested_bytes")->as_uint64().value_or(1));
  const Value& xell = *features.find("latency_hook")->find("state");
  const uint64_t violations = xell.find("report_order_violations")->as_uint64().value_or(0);
  const uint64_t conflicts = xell.find("report_conflicts")->as_uint64().value_or(0);
  std::printf("  XeLL: %llu frames reported, %llu unknown ids, %llu mislabelled reports, %llu conflicts\n",
              static_cast<unsigned long long>(xell.find("frames_reported")->as_uint64().value_or(0)),
              static_cast<unsigned long long>(xell.find("report_ids_unknown")->as_uint64().value_or(0)),
              static_cast<unsigned long long>(violations), static_cast<unsigned long long>(conflicts));
  VI_CHECK_EQ(xell.find("report_ids_unknown")->as_uint64().value_or(1), uint64_t{0});
  // Every frame carries its own XeLL report, attributed in time order. The one exception is a frame whose report
  // libxell labelled with another frame's id: xellGetFramesReports is a debugging aid (xell.h:230-236) and, with XeSS-FG
  // on, about 1 run in 25 returned e.g. frame 1's report under id 0 next to frame 0's own (dump of the reports per poll,
  // 2026-12-11). refrender attributes such a report to nothing and counts it (xell_latency.cpp poll()), so a frame may
  // lack its report only if as many mislabelled reports were seen.
  uint64_t without_report = 0;
  const FrameRecord* prev = nullptr;
  for (const FrameRecord& f : r.records) {
    if (f.fg_frames_presented < 1 || !f.xell)
      std::printf("  frame %u: present hr 0x%08X, %u frames presented, XeLL report %s\n", f.frame_id,
                  static_cast<unsigned>(f.present_hr.value_or(0)), f.fg_frames_presented, f.xell ? "yes" : "no");
    VI_CHECK(f.fg_frames_presented >= 1);
    if (!f.xell) {
      ++without_report;
      continue;
    }
    VI_CHECK_EQ(f.xell->frame_id, f.frame_id);
    if (prev) VI_CHECK(prev->xell->sim_start_ns < f.xell->sim_start_ns);
    prev = &f;
  }
  VI_CHECK(without_report <= violations + conflicts);
}
