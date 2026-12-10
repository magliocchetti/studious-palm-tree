// pso_cache knob: "on" stores the pipeline library and a second "on" run loads it (no misses); "cold" deletes it and
// recompiles scene_ps at run time with a random salt, so two cold starts produce different scene_ps hashes; on, off
// and cold all produce identical images (the salted branch is never taken).
#include <filesystem>
#include <string>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;

namespace {

RunResult render(const std::string& mode) {
  Settings s = light_settings();
  s.set("pso_cache", mode);
  RunResult r = run_or_skip(headless_options(s, 8, 160, 100));
  VI_CHECK_EQ(r.exit_code, kExitOk);
  VI_CHECK_EQ(r.scene_ps_sha256.size(), size_t{64});
  return r;
}

std::string pso_str(const RunResult& r, const char* key) {
  const vi::json::Value* p = r.summary.find("pso");
  const vi::json::Value* v = p ? p->find(key) : nullptr;
  return v && v->as_string() ? *v->as_string() : std::string();
}

uint64_t pso_num(const RunResult& r, const char* key) {
  const vi::json::Value* p = r.summary.find("pso");
  const vi::json::Value* v = p ? p->find(key) : nullptr;
  return v ? v->as_uint64().value_or(UINT64_MAX) : UINT64_MAX;
}

}  // namespace

VI_TEST(cache_on_then_warm_on) {
  const std::filesystem::path data = ensure_test_data_dir();
  std::error_code ec;
  std::filesystem::remove_all(data / "refrender" / "pso_cache", ec);
  const RunResult first = render("on");
  VI_CHECK_EQ(pso_str(first, "open_result"), std::string("fresh"));
  VI_CHECK(pso_num(first, "misses") > 0);
  VI_CHECK(std::filesystem::exists(data / "refrender" / "pso_cache" / "refrender.vipl"));
  const RunResult second = render("on");
  VI_CHECK_EQ(pso_str(second, "open_result"), std::string("loaded"));
  VI_CHECK_EQ(pso_num(second, "misses"), uint64_t{0});
  VI_CHECK(pso_num(second, "hits") > 0);
  VI_CHECK_EQ(pso_str(second, "scene_ps_source"), std::string("embedded"));
  VI_CHECK_EQ(first.scene_ps_sha256, second.scene_ps_sha256);
  VI_CHECK_EQ(first.image_sha256, second.image_sha256);
}

VI_TEST(two_cold_starts_differ_images_identical) {
  ensure_test_data_dir();
  const RunResult on = render("on");
  const RunResult off = render("off");
  const RunResult cold1 = render("cold");
  const RunResult cold2 = render("cold");
  VI_CHECK_EQ(pso_str(cold1, "scene_ps_source"), std::string("runtime_dxc"));
  VI_CHECK_EQ(pso_str(cold2, "open_result"), std::string("fresh"));  // the library was deleted
  VI_CHECK(cold1.scene_ps_sha256 != cold2.scene_ps_sha256);
  VI_CHECK(cold1.scene_ps_sha256 != on.scene_ps_sha256);
  VI_CHECK_EQ(on.scene_ps_sha256, off.scene_ps_sha256);
  VI_CHECK(pso_num(off, "direct_creates") > 0);
  VI_CHECK_EQ(on.image_sha256, off.image_sha256);
  VI_CHECK_EQ(on.image_sha256, cold1.image_sha256);
  VI_CHECK_EQ(on.image_sha256, cold2.image_sha256);
}
