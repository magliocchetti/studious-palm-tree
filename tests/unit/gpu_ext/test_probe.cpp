// probe_gpu_ext(false): the quick, window-free capability probe the integrator wires into hw_probe.
#include <windows.h>

#include <cstdio>
#include <string>

#include "json_query.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/gpu_ext/probe.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::test_gpu_ext;

VI_TEST(probe_gpu_ext_quick_shape) {
  const vi::json::Value r = vi::gpu_ext::probe_gpu_ext(false);
  std::printf("---- probe_gpu_ext(false) ----\n%s\n", r.dump(2).c_str());
  VI_CHECK_EQ(as_str(at(r, {"schema"})).value_or(""), std::string("vi.gpu_ext.probe/1"));
  VI_CHECK(!flag(r, {"benchmarks"}));
  for (const char* k : {"d3d12", "xess", "directstorage", "npu"}) {
    const auto* v = at(r, {k});
    VI_CHECK(v && v->is_object());
    VI_CHECK(!(v && v->find("error") && k != std::string("d3d12")));  // no probe threw
  }
  VI_CHECK(at(r, {"frame_pacing"}) == nullptr);  // benchmarks only
  if (at(r, {"d3d12", "error"})) VI_SKIP("no D3D12 device on this machine");
  VI_CHECK(as_str(at(r, {"d3d12", "adapter"})).has_value());
  const std::string fl = as_str(at(r, {"d3d12", "max_feature_level"})).value_or("");
  VI_CHECK(fl == "12_0" || fl == "12_1" || fl == "12_2");
  // Which D3D12 runtime got loaded is reported, not asserted: the OS runtime wins when it is newer than
  // the redistributed Agility SDK.
  VI_INFO("D3D12Core loaded from: %s", as_str(at(r, {"d3d12", "d3d12core_path"})).value_or("?").c_str());
  if (flag(r, {"directstorage", "dll_present"})) {
    VI_CHECK(flag(r, {"directstorage", "memory", "verify", "verified"}));
    VI_CHECK(flag(r, {"directstorage", "gpu_buffer", "verify", "verified"}));
  }
}

// Opt-in: the full benchmark probe (256 MiB x 3 DirectStorage passes + 600/600 frame pacing, shows a
// window). Enable with VI_GPU_EXT_BENCH=1; VI_GPU_EXT_BENCH_OUT=<file> also writes the JSON there.
// Only structural checks: the numbers are for the integrator's quiet-machine run.
VI_TEST(probe_gpu_ext_full_benchmark_opt_in) {
  char flag_buf[8] = {};
  if (GetEnvironmentVariableA("VI_GPU_EXT_BENCH", flag_buf, sizeof flag_buf) == 0 || flag_buf[0] != '1')
    VI_SKIP("set VI_GPU_EXT_BENCH=1 to run the full gpu_ext benchmark probe");
  const vi::json::Value r = vi::gpu_ext::probe_gpu_ext(true);
  const std::string text = r.dump(2);
  std::printf("---- probe_gpu_ext(true) ----\n%s\n", text.c_str());
  char out_path[1024] = {};
  const DWORD n = GetEnvironmentVariableA("VI_GPU_EXT_BENCH_OUT", out_path, sizeof out_path);
  if (n > 0 && n < sizeof out_path) {
    if (FILE* f = std::fopen(out_path, "wb")) {
      std::fwrite(text.data(), 1, text.size(), f);
      std::fclose(f);
      VI_INFO("wrote %s", out_path);
    } else {
      VI_WARN("could not write %s", out_path);
    }
  }
  VI_CHECK(flag(r, {"benchmarks"}));
  VI_CHECK(at(r, {"frame_pacing"}) != nullptr);
  if (flag(r, {"directstorage", "dll_present"})) {
    VI_CHECK(flag(r, {"directstorage", "memory", "verify", "verified"}));
    VI_CHECK(flag(r, {"directstorage", "gpu_buffer", "verify", "verified"}));
  }
}
