// upscaler=xess_sr: 64 headless frames at a 1920x1200 output with the Balanced preset. The internal extent is the
// xessGetOptimalInputResolution answer (960x600: Balanced is a fixed 2.0x since XeSS 1.3,
// xess_sr_developer_guide_english.md "Resolution scaling (fixed)", and STATE.md measured the same), xessD3D12Execute
// succeeded for every rendered frame, and the upscaled output is not a constant image. Exits 77 only when libxess.dll
// or a D3D12 device is missing.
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

void require_xess() {
  const FeatureRegistration* r = find_feature(FeatureKind::Upscaler, "xess_sr");
  if (!r) VI_SKIP("xess_sr is not registered (built without the XeSS SDK headers)");
  if (const FeatureAvailability a = r->availability(); !a.available) VI_SKIP(a.reason);
}

uint64_t field(const Value& v, const char* name) { return v.find(name)->as_uint64().value_or(0); }

// Runs `frames` headless frames with xess_quality = `quality` at 1920x1200 and checks the run and the extent contract.
RunResult run_xess(const char* quality, uint64_t frames, uint32_t want_w, uint32_t want_h) {
  ensure_test_data_dir();
  Settings s = light_settings();
  s.set("upscaler", "xess_sr");
  s.set("xess_quality", quality);
  RunOptions o = headless_options(s, frames, 1920, 1200);
  o.keep_last_image = true;
  RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  const Value& up = *r.summary.find("features")->find("upscaler");
  VI_CHECK_EQ(*up.find("name")->as_string(), std::string("xess_sr"));
  const Value& state = *up.find("state");
  VI_CHECK_EQ(*state.find("quality")->as_string(), std::string(quality));
  const Value& internal = *r.summary.find("internal_extent");
  const Value& optimal = *state.find("optimal_input");
  VI_CHECK_EQ(field(internal, "width"), field(optimal, "width"));
  VI_CHECK_EQ(field(internal, "height"), field(optimal, "height"));
  VI_CHECK_EQ(field(internal, "width"), uint64_t{want_w});
  VI_CHECK_EQ(field(internal, "height"), uint64_t{want_h});
  VI_CHECK_EQ(field(state, "executes"), r.frames_rendered);
  VI_CHECK_EQ(r.frames_rendered, frames);
  for (const FrameRecord& f : r.records) VI_CHECK_EQ(f.upscaler, std::string("xess_sr"));
  return r;
}

}  // namespace

VI_TEST(balanced_1920x1200_64_frames) {
  require_xess();
  const RunResult r = run_xess("balanced", 64, 960, 600);
  // Not constant: a substantial share of the output differs from its bottom-right corner (background).
  VI_REQUIRE(r.image_width == 1920 && r.image_height == 1200);
  VI_REQUIRE(r.last_image.size() == size_t{1920} * 1200 * 4);
  const uint8_t* corner = &r.last_image[r.last_image.size() - 4];
  size_t differing = 0;
  for (size_t i = 0; i < r.last_image.size(); i += 4)
    differing += r.last_image[i] != corner[0] || r.last_image[i + 1] != corner[1] || r.last_image[i + 2] != corner[2];
  std::printf("  %zu of %zu output pixels differ from the corner\n", differing, r.last_image.size() / 4);
  VI_CHECK(differing > r.last_image.size() / 4 / 100);
}

VI_TEST(ultra_performance_input_extent) {
  require_xess();
  run_xess("ultra_performance", 4, 640, 400);  // fixed 3.0x (same guide table)
}
