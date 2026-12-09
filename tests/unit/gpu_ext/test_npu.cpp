// DXCore adapter enumeration (GPU + NPU). Passes when no NPU is exposed, but says so in the log.
#include <cstdio>
#include <string>

#include "json_query.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/gpu_ext/npu_probe.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::test_gpu_ext;

namespace {
const vi::json::Value& probe() {
  static const vi::json::Value v = [] {
    vi::json::Value r = vi::gpu_ext::probe_npu();
    std::printf("---- probe_npu ----\n%s\n", r.dump(2).c_str());
    return r;
  }();
  return v;
}
}  // namespace

VI_TEST(dxcore_factory_and_attribute_lists) {
  const auto& r = probe();
  VI_REQUIRE(flag(r, {"factory_created"}));
  for (const char* list : {"D3D12_GENERIC_ML", "D3D12_CORE_COMPUTE", "D3D12_GRAPHICS"}) {
    VI_CHECK(at(r, {"lists", list, "count"}) != nullptr);  // CreateAdapterList succeeded
  }
  if (num(r, {"lists", "D3D12_GRAPHICS", "count"}, 0) < 1) VI_SKIP("no D3D12 graphics adapter visible to DXCore");
  // A D3D12 graphics adapter is by definition also a core-compute adapter.
  VI_CHECK(num(r, {"lists", "D3D12_CORE_COMPUTE", "count"}, 0) >= num(r, {"lists", "D3D12_GRAPHICS", "count"}, 0));
}

VI_TEST(dxcore_adapter_properties_are_consistent) {
  const auto& r = probe();
  VI_REQUIRE(flag(r, {"factory_created"}));
  const auto* adapters = as_array(at(r, {"adapters"}));
  VI_REQUIRE(adapters);
  VI_CHECK_EQ(static_cast<double>(adapters->size()), num(r, {"adapter_count"}));
  for (const auto& a : *adapters) {
    const auto desc = as_str(a.find("driver_description"));
    VI_CHECK(desc.has_value() && !desc->empty());
    VI_CHECK(as_str(a.find("luid")).has_value());
    VI_CHECK(as_bool(a.find("is_hardware")).has_value());
    const auto* lists = as_array(a.find("in_lists"));
    VI_CHECK(lists && !lists->empty());
    // Attribute answers must agree with the list the adapter was enumerated from.
    const bool gfx = as_bool(at(a, {"attributes", "D3D12_GRAPHICS"})).value_or(false);
    bool in_gfx_list = false;
    if (lists)
      for (const auto& l : *lists) in_gfx_list |= as_str(&l).value_or("") == "D3D12_GRAPHICS";
    VI_CHECK(!in_gfx_list || gfx);
    std::printf("  adapter %s '%s' hw=%d integrated=%d npu=%d shared_mem=%.0f MiB\n",
                as_str(a.find("luid")).value_or("?").c_str(), desc.value_or("?").c_str(),
                as_bool(a.find("is_hardware")).value_or(false) ? 1 : 0,
                as_bool(a.find("is_integrated")).value_or(false) ? 1 : 0, as_bool(a.find("is_npu")).value_or(false) ? 1 : 0,
                as_num(a.find("shared_system_memory")).value_or(0) / (1024.0 * 1024.0));
  }
}

VI_TEST(dxcore_npu_identification) {
  const auto& r = probe();
  VI_REQUIRE(flag(r, {"factory_created"}));
  if (!flag(r, {"npu_found"})) {
    VI_INFO("DXCore exposes no NPU (no adapter with HARDWARE_TYPE_NPU or ML-only attributes) - not a failure");
    return;
  }
  const auto* npu = at(r, {"npu"});
  VI_REQUIRE(npu && npu->is_object());
  VI_CHECK(as_bool(npu->find("is_npu")).value_or(false));
  VI_CHECK(as_bool(at(*npu, {"attributes", "D3D12_GENERIC_ML"})).value_or(false) ||
           as_bool(at(*npu, {"attributes", "HARDWARE_TYPE_NPU"})).value_or(false));
  VI_CHECK(!as_bool(at(*npu, {"attributes", "D3D12_GRAPHICS"})).value_or(true));
  VI_INFO("NPU: '%s' (reason: %s, Intel AI Boost: %s)", as_str(npu->find("driver_description")).value_or("?").c_str(),
          as_str(npu->find("npu_reason")).value_or("?").c_str(),
          as_bool(npu->find("intel_ai_boost")).value_or(false) ? "yes" : "no");
}
