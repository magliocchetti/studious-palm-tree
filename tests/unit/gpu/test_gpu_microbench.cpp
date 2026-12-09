// Microbenchmark smoke test: runs the full default configuration and checks that every phase produced
// finite, positive, verified results. No performance thresholds are asserted (the machine is shared;
// numbers printed here are informational only).
#include <cmath>
#include <cstdio>

#include "gpu_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/gpu/microbench.h"
#include "vi/gpu/probe.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::gpu;
using namespace vi::gpu::test;

namespace {
bool finite_positive(double x) { return std::isfinite(x) && x > 0.0; }
}  // namespace

VI_TEST(microbench_smoke) {
  auto dev = device_or_skip();
  const vi::json::Value r = run_microbench(*dev);
  std::printf("MICROBENCH %s\n", r.dump(0).c_str());

  VI_CHECK(r.find("error") == nullptr);
  VI_CHECK(juint(r.find("timestamp_frequency_hz")) > 0);

  VI_CHECK(jpath(r, {"fp32_fma", "error"}) == nullptr);
  VI_CHECK(jbool(jpath(r, {"fp32_fma", "results_finite"})));
  VI_CHECK(finite_positive(jnum(jpath(r, {"fp32_fma", "best_tflops"}))));
  VI_CHECK(finite_positive(jnum(jpath(r, {"fp32_fma", "median_tflops"}))));

  for (const char* phase : {"copy_compute", "copy_engine"}) {
    VI_CHECK(jpath(r, {phase, "error"}) == nullptr);
    VI_CHECK(jbool(jpath(r, {phase, "verified"})));
    VI_CHECK(finite_positive(jnum(jpath(r, {phase, "best_GBps"}))));
    VI_CHECK(finite_positive(jnum(jpath(r, {phase, "median_GBps"}))));
  }

  VI_CHECK(jpath(r, {"empty_dispatch", "error"}) == nullptr);
  VI_CHECK(finite_positive(jnum(jpath(r, {"empty_dispatch", "back_to_back_us_per_dispatch"}))));
  VI_CHECK(finite_positive(jnum(jpath(r, {"empty_dispatch", "serialized_us_per_dispatch"}))));

  VI_CHECK(jpath(r, {"reference", "fp32_tflops_spec"}) != nullptr);
  VI_CHECK(finite_positive(jnum(r.find("elapsed_s"))));
  expect_no_validation_errors(*dev);
}

VI_TEST(probe_with_benchmarks) {
  try {
    (void)Device::create();
  } catch (const NoAdapterError& e) {
    VI_SKIP(std::string("no hardware D3D12 adapter: ") + e.what());
  }
  const vi::json::Value p = probe_gpu(true);
  VI_CHECK(jbool(p.find("ok")));
  VI_CHECK(p.find("microbench") != nullptr);
  VI_CHECK(jbool(jpath(p, {"microbench", "copy_compute", "verified"})));
  VI_CHECK(finite_positive(jnum(jpath(p, {"microbench", "fp32_fma", "best_tflops"}))));
  std::printf("PROBE_RUNTIME %s\n", jpath(p, {"runtime"})->dump(0).c_str());
  std::printf("PROBE_SM_VERIFY %s\n", jpath(p, {"shader_model_verification"})->dump(0).c_str());
}
