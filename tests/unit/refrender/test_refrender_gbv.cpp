// D3D12 debug layer + GPU-based validation (VI_D3D12_DEBUG=1, VI_D3D12_GBV=1 set by CTest): zero debug-layer errors
// with both barrier models. Gated on OA-5 (Graphics Tools): while the debug layer cannot load on this machine
// (DXGI_ERROR_SDK_COMPONENT_MISSING) the test exits 77 instead of passing vacuously.
#include <string>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;

VI_TEST(zero_validation_errors_enhanced_and_legacy) {
  ensure_test_data_dir();
  // Belt and braces when the executable is started by hand.
  SetEnvironmentVariableW(L"VI_D3D12_DEBUG", L"1");
  SetEnvironmentVariableW(L"VI_D3D12_GBV", L"1");
  for (const char* barriers : {"enhanced", "legacy"}) {
    Settings s = light_settings();
    s.set("barriers", barriers);
    const RunResult r = run_or_skip(headless_options(s, 16, 160, 100));
    if (!r.debug_layer_active) {
      const vi::json::Value* v = r.summary.find("validation_layer");
      const vi::json::Value* err = v ? v->find("error") : nullptr;
      VI_SKIP(std::string("D3D12 debug layer unavailable (OA-5 Graphics Tools): ") +
              (err && err->as_string() ? *err->as_string() : std::string("not active")));
    }
    VI_CHECK_EQ(r.exit_code, kExitOk);
    if (r.validation_errors) std::printf("  barriers=%s: %u debug-layer errors\n", barriers, r.validation_errors);
    VI_CHECK_EQ(r.validation_errors, 0u);
  }
}
