// XeSS 3 SDK probe tests: SR context + every quality preset for 1920x1200, FG / XeLL headless contexts.
#include <cmath>
#include <cstdio>
#include <optional>

#include "json_query.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/gpu_ext/d3d12_context.h"
#include "vi/gpu_ext/xess_probe.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::test_gpu_ext;

namespace {

// One probe per process: xessD3D12Init JITs the XeSS kernels, no need to pay for it per test case.
const vi::json::Value& probe() {
  static const vi::json::Value v = [] {
    auto ctx = vi::gpu_ext::create_d3d12_context();
    if (!ctx) VI_WARN("no D3D12 device: %s", ctx.error().c_str());
    vi::json::Value r = vi::gpu_ext::probe_xess(ctx ? ctx->device.Get() : nullptr, {});
    std::printf("---- probe_xess ----\n%s\n", r.dump(2).c_str());
    return r;
  }();
  return v;
}

void require_dll(const char* section) {
  const auto& r = probe();
  if (!flag(r, {"available"})) VI_SKIP("vi_gpu_ext built without XeSS SDK headers");
  if (!flag(r, {section, "dll_present"})) VI_SKIP(std::string(section) + " DLL not found next to the test executable");
}

void require_device() {
  if (at(probe(), {"device_error"})) VI_SKIP("no D3D12 device on this machine");
}

}  // namespace

VI_TEST(xess_sdk_dlls_deployed_next_to_exe) {
  const auto& r = probe();
  if (!flag(r, {"available"})) VI_SKIP("vi_gpu_ext built without XeSS SDK headers");
  const auto* dlls = as_array(at(r, {"sdk_dir_dlls"}));
  VI_REQUIRE(dlls);
  int runtime_present = 0;
  for (const auto& d : *dlls) {
    const auto name = as_str(d.find("name")).value_or("?");
    const bool present = as_bool(d.find("present")).value_or(false);
    const auto ver = as_str(d.find("file_version"));
    std::printf("  %-18s present=%d version=%s\n", name.c_str(), present ? 1 : 0, ver.value_or("-").c_str());
    if (name == "libxess.dll" || name == "libxess_fg.dll" || name == "libxell.dll") {
#if defined(VI_TEST_EXPECT_XESS_DLLS)
      VI_CHECK(present);  // the SDK ships it, so vi_gpu_ext_deploy() must have copied it
#endif
      if (present) {
        ++runtime_present;
        VI_CHECK(ver.has_value() && *ver != "0.0.0.0");  // a real, versioned PE image
      }
    }
  }
  if (runtime_present == 0) VI_SKIP("no XeSS runtime DLL next to the test executable");
}

VI_TEST(xess_sr_version_and_exports) {
  require_dll("sr");
  const auto& r = probe();
  const auto* missing = as_array(at(r, {"sr", "missing_exports"}));
  VI_REQUIRE(missing);
  VI_CHECK(missing->empty());  // every function this probe uses is exported under its header name
  VI_CHECK_EQ(num(r, {"sr", "get_version_result", "code"}), 0.0);
  const auto ver = as_str(at(r, {"sr", "version"}));
  VI_REQUIRE(ver.has_value());
  VI_CHECK(*ver != "0.0.0");
  VI_CHECK(as_str(at(r, {"sr", "dll", "file_version"})).has_value());
}

VI_TEST(xess_sr_context_and_all_presets_1920x1200) {
  require_dll("sr");
  require_device();
  const auto& r = probe();
  VI_REQUIRE(flag(r, {"sr", "context_created"}));
  VI_CHECK(num(r, {"sr", "create_context_result", "code"}) >= 0.0);
  VI_CHECK_EQ(num(r, {"sr", "destroy_context_result", "code"}), 0.0);
  VI_CHECK(at(r, {"sr", "is_optimal_driver_result"}) != nullptr);

  const auto* presets = as_array(at(r, {"sr", "presets"}));
  VI_REQUIRE(presets);
  VI_CHECK_EQ(presets->size(), size_t{7});  // every xess_quality_settings_t enumerator in xess.h
  const double out_w = 1920, out_h = 1200;
  for (const auto& p : *presets) {
    const auto name = as_str(p.find("preset")).value_or("?");
    VI_CHECK_EQ(as_num(at(p, {"result", "code"})).value_or(-999), 0.0);
    const double ow = as_num(at(p, {"optimal", "width"})).value_or(0);
    const double oh = as_num(at(p, {"optimal", "height"})).value_or(0);
    const double mnw = as_num(at(p, {"min", "width"})).value_or(-1);
    const double mxw = as_num(at(p, {"max", "width"})).value_or(-1);
    const double mnh = as_num(at(p, {"min", "height"})).value_or(-1);
    const double mxh = as_num(at(p, {"max", "height"})).value_or(-1);
    const double doc = as_num(p.find("documented_scale")).value_or(0);
    std::printf("  %-20s optimal %4.0fx%4.0f  range [%4.0fx%4.0f .. %4.0fx%4.0f]  scale %.3f (doc %.1f)\n",
                name.c_str(), ow, oh, mnw, mnh, mxw, mxh, ow > 0 ? out_w / ow : 0.0, doc);
    VI_CHECK(ow > 0 && oh > 0);
    VI_CHECK(ow <= out_w && oh <= out_h);
    VI_CHECK(mnw <= ow && ow <= mxw);
    VI_CHECK(mnh <= oh && oh <= mxh);
    // Input keeps the output aspect ratio (xess.h note) within rounding of one pixel.
    VI_CHECK(std::fabs(ow / oh - out_w / out_h) <= out_w / out_h * (1.0 / oh + 1.0 / ow) + 1e-9);
    // Fixed preset -> scale mapping documented in xess_sr_developer_guide_english.md (XeSS >= 1.3).
    VI_CHECK(std::fabs(out_w / ow - doc) <= 0.02 * doc);
    if (name == "AA") {
      VI_CHECK_EQ(ow, out_w);
      VI_CHECK_EQ(oh, out_h);
    }
  }
}

VI_TEST(xess_sr_full_init_balanced) {
  require_dll("sr");
  require_device();
  const auto& r = probe();
  VI_REQUIRE(flag(r, {"sr", "context_created"}));
  VI_REQUIRE(at(r, {"sr", "init"}) != nullptr);
  VI_CHECK(flag(r, {"sr", "init", "ok"}));
  VI_CHECK_EQ(num(r, {"sr", "init", "readback_output", "width"}), 1920.0);
  VI_CHECK_EQ(num(r, {"sr", "init", "readback_output", "height"}), 1200.0);
  VI_CHECK_EQ(vi::gpu_ext::d3d12_debug_error_count(), 0u);  // only non-zero with VI_GPU_EXT_D3D12_DEBUG=1
}

VI_TEST(xess_fg_headless_context) {
  require_dll("fg");
  require_device();
  const auto& r = probe();
  const auto* missing = as_array(at(r, {"fg", "missing_exports"}));
  VI_REQUIRE(missing);
  VI_CHECK(missing->empty());
  VI_CHECK(as_str(at(r, {"fg", "version"})).has_value());
  VI_CHECK(as_str(at(r, {"fg", "swapchain_init"})).has_value());  // honest "requires swapchain" note
  if (!flag(r, {"fg", "context_created"})) {
    // Context creation is the D3D12 feature check of XeSS-FG; report the reason instead of hiding it.
    VI_WARN("XeSS-FG context not created: %s",
            as_str(at(r, {"fg", "create_context_result", "name"})).value_or("?").c_str());
    VI_SKIP("XeSS-FG context creation refused on this device/driver (see log)");
  }
  VI_CHECK(num(r, {"fg", "max_supported_interpolations"}, 0) >= 1.0);
  VI_CHECK_EQ(num(r, {"fg", "destroy_result", "code"}), 0.0);
}

VI_TEST(xell_headless_context) {
  require_dll("xell");
  require_device();
  const auto& r = probe();
  const auto* missing = as_array(at(r, {"xell", "missing_exports"}));
  VI_REQUIRE(missing);
  VI_CHECK(missing->empty());
  VI_CHECK(as_str(at(r, {"xell", "version"})).has_value());
  if (!flag(r, {"xell", "context_created"})) {
    VI_WARN("XeLL context not created: %s",
            as_str(at(r, {"xell", "create_context_result", "name"})).value_or("?").c_str());
    VI_SKIP("XeLL context creation refused on this device/driver (see log)");
  }
  VI_CHECK_EQ(num(r, {"xell", "default_sleep_mode", "result", "code"}), 0.0);
  VI_CHECK_EQ(num(r, {"xell", "destroy_result", "code"}), 0.0);
}
