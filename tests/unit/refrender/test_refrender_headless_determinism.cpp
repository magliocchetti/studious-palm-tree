// Headless determinism: 64 frames at 320x200 rendered twice give the same readback SHA-256 (chained over every
// frame); the output corners equal the background clear colour; enhanced and legacy barriers give identical bytes.
// (Byte equality of the two barrier models is only a proxy for barrier correctness on this UMA driver; see
// summary.json validation_layer.barrier_correctness.)
#include <array>
#include <cstdint>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;

namespace {

constexpr uint32_t kW = 320, kH = 200;
constexpr std::array<uint8_t, 4> kBackgroundRGBA = {16, 24, 40, 255};

std::array<uint8_t, 4> pixel(const RunResult& r, uint32_t x, uint32_t y) {
  const size_t o = (static_cast<size_t>(y) * r.image_width + x) * 4;
  return {r.last_image[o], r.last_image[o + 1], r.last_image[o + 2], r.last_image[o + 3]};
}

RunResult render(const Settings& s) {
  ensure_test_data_dir();
  RunOptions o = headless_options(s, 64, kW, kH);
  o.keep_last_image = true;
  RunResult r = run_or_skip(o);
  VI_CHECK_EQ(r.exit_code, kExitOk);
  VI_CHECK_EQ(r.exit_reason, std::string("completed"));
  VI_CHECK_EQ(r.records.size(), size_t{64});
  VI_CHECK_EQ(r.image_sha256.size(), size_t{64});
  VI_REQUIRE(r.image_width == kW && r.image_height == kH && r.last_image.size() == size_t{kW} * kH * 4);
  return r;
}

}  // namespace

VI_TEST(two_runs_same_bytes_corners_are_background) {
  const Settings s;  // default scene (20000 objects, 262144 particles)
  const RunResult a = render(s);
  const RunResult b = render(s);
  VI_CHECK_EQ(a.image_sha256, b.image_sha256);
  VI_CHECK_EQ(a.last_image_sha256, b.last_image_sha256);
  VI_CHECK(a.last_image == b.last_image);
  for (const auto& [x, y] : {std::pair<uint32_t, uint32_t>{0, 0}, {kW - 1, 0}, {0, kH - 1}, {kW - 1, kH - 1}}) {
    const auto p = pixel(a, x, y);
    if (p != kBackgroundRGBA)
      std::printf("  corner (%u,%u) = %u %u %u %u\n", x, y, p[0], p[1], p[2], p[3]);
    VI_CHECK(p == kBackgroundRGBA);
  }
  // The scene is really there: a good share of pixels is not background.
  size_t covered = 0;
  for (uint32_t y = 0; y < kH; ++y)
    for (uint32_t x = 0; x < kW; ++x) covered += pixel(a, x, y) != kBackgroundRGBA;
  std::printf("  non-background pixels in the last frame: %zu of %u\n", covered, kW * kH);
  VI_CHECK(covered > size_t{kW} * kH / 20);
  // Every pixel is opaque.
  for (size_t i = 3; i < a.last_image.size(); i += 4) {
    if (a.last_image[i] != 255) {
      VI_CHECK(false);
      break;
    }
  }
}

VI_TEST(enhanced_and_legacy_barriers_identical) {
  Settings enhanced;
  Settings legacy;
  legacy.set("barriers", "legacy");
  const RunResult e = render(enhanced);
  const RunResult l = render(legacy);
  VI_CHECK_EQ(e.image_sha256, l.image_sha256);
  VI_CHECK(e.last_image == l.last_image);
}

VI_TEST(different_seed_different_image) {
  Settings a = light_settings();
  Settings b = light_settings();
  b.set("seed", 7);
  VI_CHECK(render(a).image_sha256 != render(b).image_sha256);
}
