// Device bring-up, runtime (Agility) detection, capability dump and the probe API.
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#include "gpu_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/gpu/caps.h"
#include "vi/gpu/kernels.h"
#include "vi/gpu/probe.h"
#include "vi/gpu/uma_allocator.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::gpu;
using namespace vi::gpu::test;

VI_TEST(gpu_string_helpers) {
  VI_CHECK_EQ(feature_level_string(D3D_FEATURE_LEVEL_12_2), std::string("12_2"));
  VI_CHECK_EQ(feature_level_string(D3D_FEATURE_LEVEL_12_0), std::string("12_0"));
  VI_CHECK_EQ(shader_model_string(D3D_SHADER_MODEL_6_8), std::string("6.8"));
  VI_CHECK_EQ(shader_model_string(D3D_SHADER_MODEL_6_10), std::string("6.10"));
  VI_CHECK_EQ(shader_model_string(D3D_SHADER_MODEL_5_1), std::string("5.1"));
  VI_CHECK_EQ(to_utf8(L"Arc 140V µ"), std::string("Arc 140V \xc2\xb5"));
  VI_CHECK(to_wide("abc") == std::wstring(L"abc"));
}

VI_TEST(gpu_uma_strategy_selection_rules) {
  MemoryArchitecture m;
  m.uma = true;
  m.cache_coherent_uma = false;
  m.gpu_upload_heap = true;
  VI_CHECK(choose_uma_strategy(m) == UmaStrategy::GpuUploadHeap);
  m.gpu_upload_heap = false;
  VI_CHECK(choose_uma_strategy(m) == UmaStrategy::CustomHeapL0);
  m.uma = false;
  VI_CHECK(choose_uma_strategy(m) == UmaStrategy::ClassicStaging);
}

VI_TEST(gpu_device_create_and_runtime) {
  auto dev = device_or_skip();
  VI_REQUIRE(dev->d3d() != nullptr);
  VI_CHECK(dev->feature_level() >= D3D_FEATURE_LEVEL_12_0);

  const AdapterInfo& a = dev->adapter_info();
  VI_CHECK(!a.name.empty());
  VI_CHECK(a.vendor_id != 0);
  VI_CHECK((a.flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0);
  VI_CHECK(a.umd_version_valid);
  int dots = 0;
  for (char c : a.umd_version) dots += c == '.';
  VI_CHECK_EQ(dots, 3);

  const RuntimeInfo& rt = dev->runtime();
  VI_CHECK(rt.d3d12core_loaded);
  VI_CHECK(!rt.d3d12core_path.empty());
  // The test exe exports the Agility opt-in symbols with the pinned SDK version and path.
  VI_CHECK(rt.exe_exports_found);
  VI_CHECK_EQ(rt.exe_sdk_version, static_cast<uint32_t>(VI_D3D12_SDK_VERSION));
  VI_CHECK_EQ(rt.exe_sdk_path, std::string(".\\D3D12\\"));
  VI_CHECK_EQ(rt.header_sdk_version, static_cast<uint32_t>(D3D12_SDK_VERSION));
  // vi_copy_runtime_dlls must have placed the redistributable next to the exe.
  VI_CHECK(rt.exe_local_d3d12core_present);
  if (rt.agility_exe_local) {
    VI_CHECK(rt.d3d12core_version == rt.exe_local_d3d12core_version);
  }
  std::printf("RUNTIME %s\n", rt.to_json().dump(0).c_str());
  std::printf("AGILITY_EXE_LOCAL_LOADED=%s D3D12Core=%s (%s)\n", rt.agility_exe_local ? "yes" : "no",
              rt.d3d12core_path.c_str(), rt.d3d12core_version.c_str());
  expect_no_validation_errors(*dev);
}

VI_TEST(gpu_caps_dump) {
  auto dev = device_or_skip();
  const vi::json::Value caps = query_caps(dev->d3d(), dev->adapter());

  for (const char* key : {"adapter", "driver", "video_memory", "architecture1", "max_feature_level",
                          "highest_shader_model", "root_signature", "options", "features", "heap_properties",
                          "variable_groupshared_limits", "summary"})
    VI_CHECK(caps.find(key) != nullptr);

  // Every D3D12_OPTIONS* struct in the Agility 1.621 header is present (supported or with an HRESULT).
  const vi::json::Value* opts = caps.find("options");
  VI_REQUIRE(opts != nullptr);
  int options_supported = 0;
  for (int i = 0; i <= 22; ++i) {
    const std::string key = i == 0 ? "D3D12_OPTIONS" : "D3D12_OPTIONS" + std::to_string(i);
    const vi::json::Value* o = opts->find(key);
    VI_CHECK(o != nullptr);
    if (o) {
      VI_CHECK(o->find("supported") != nullptr);
      options_supported += jbool(o->find("supported"));
      if (!jbool(o->find("supported"))) VI_CHECK(!jstr(o->find("hresult")).empty());
    }
  }
  VI_CHECK(options_supported >= 13);  // OPTIONS..OPTIONS12 exist on any FL 12_x runtime

  for (const char* key : {"SHADER_CACHE", "GPU_VIRTUAL_ADDRESS_SUPPORT", "SERIALIZATION", "EXISTING_HEAPS"})
    VI_CHECK(jpath(caps, {"features", key, "supported"}) != nullptr);

  // Cross-check the dump against direct queries.
  const MemoryArchitecture m = query_memory_architecture(dev->d3d());
  VI_CHECK(m.queried);
  VI_CHECK_EQ(jbool(jpath(caps, {"architecture1", "UMA"})), m.uma);
  VI_CHECK_EQ(jbool(jpath(caps, {"architecture1", "CacheCoherentUMA"})), m.cache_coherent_uma);
  VI_CHECK_EQ(jbool(jpath(caps, {"options", "D3D12_OPTIONS16", "GPUUploadHeapSupported"})), m.gpu_upload_heap);
  VI_CHECK_EQ(jbool(jpath(caps, {"summary", "gpu_upload_heap"})), m.gpu_upload_heap);
  VI_CHECK_EQ(jstr(jpath(caps, {"driver", "umd_version"})), dev->adapter_info().umd_version);

  // The embedded shaders are SM 6.6: the device must report >= 6.6.
  const D3D_SHADER_MODEL sm = query_highest_shader_model(dev->d3d());
  VI_CHECK(sm >= D3D_SHADER_MODEL_6_6);
  VI_CHECK_EQ(jstr(caps.find("highest_shader_model")), shader_model_string(sm));
  VI_CHECK(!jstr(caps.find("max_feature_level")).empty());

  // Wave lane counts must be sane powers of two (Xe2: SIMD16/SIMD32).
  const uint64_t lmin = juint(jpath(caps, {"options", "D3D12_OPTIONS1", "WaveLaneCountMin"}));
  const uint64_t lmax = juint(jpath(caps, {"options", "D3D12_OPTIONS1", "WaveLaneCountMax"}));
  VI_CHECK(lmin >= 4 && lmin <= lmax && lmax <= 128);
  VI_CHECK((lmin & (lmin - 1)) == 0 && (lmax & (lmax - 1)) == 0);

  // Variable groupshared limits (D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS): always present (supported or with an
  // HRESULT); the summary key is null exactly when the query failed, otherwise it mirrors the CS limit, which
  // cannot be below the D3D12 minimum (D3D12_CS_TGSM_BYTES_MINIMUM_SUPPORT, Agility d3d12.h).
  const vi::json::Value* gs = caps.find("variable_groupshared_limits");
  VI_REQUIRE(gs != nullptr);
  VI_REQUIRE(gs->find("supported") != nullptr);
  const vi::json::Value* gs_sum = jpath(caps, {"summary", "max_groupshared_cs_bytes"});
  VI_REQUIRE(gs_sum != nullptr);
  if (jbool(gs->find("supported"))) {
    const uint64_t cs = juint(gs->find("MaxGroupSharedMemoryPerGroupCS"));
    VI_CHECK(cs >= static_cast<uint64_t>(D3D12_CS_TGSM_BYTES_MINIMUM_SUPPORT));
    VI_CHECK(gs->find("MaxGroupSharedMemoryPerGroupAS") != nullptr);
    VI_CHECK(gs->find("MaxGroupSharedMemoryPerGroupMS") != nullptr);
    VI_CHECK_EQ(juint(gs_sum), cs);
  } else {
    VI_CHECK(!jstr(gs->find("hresult")).empty());
    VI_CHECK(gs_sum->is_null());
  }
  std::printf("VARIABLE_GROUPSHARED_LIMITS %s\n", gs->dump(0).c_str());

  std::printf("CAPS_SUMMARY %s\n", caps.find("summary")->dump(0).c_str());
  std::printf("HIGHEST_SHADER_MODEL %s (headers know up to %s)\n", shader_model_string(sm).c_str(),
              shader_model_string(D3D_HIGHEST_SHADER_MODEL).c_str());
  // Full dump for the integrator (machine-readable, one line).
  std::printf("CAPS_JSON %s\n", caps.dump(0).c_str());
  expect_no_validation_errors(*dev);
}

VI_TEST(gpu_probe_api) {
  try {
    (void)Device::create();
  } catch (const NoAdapterError& e) {
    VI_SKIP(std::string("no hardware D3D12 adapter: ") + e.what());
  }
  const vi::json::Value p = probe_gpu(false);
  VI_CHECK(jbool(p.find("ok")));
  for (const char* key :
       {"runtime", "adapter", "caps", "uma_strategy", "shader_model_verification", "pso_cache_selftest"})
    VI_CHECK(p.find(key) != nullptr);
  VI_CHECK(p.find("microbench") == nullptr);  // not requested
  VI_CHECK(!jstr(jpath(p, {"uma_strategy", "strategy"})).empty());
  // The PSO cache self-test must pass when the driver supports pipeline libraries.
  if (jbool(jpath(p, {"pso_cache_selftest", "library_supported"}), true))
    VI_CHECK(jbool(jpath(p, {"pso_cache_selftest", "ok"})));
  VI_CHECK_EQ(juint(p.find("validation_errors"), 1), 0u);
  std::printf("PROBE uma_strategy=%s pso_selftest=%s\n", jpath(p, {"uma_strategy"})->dump(0).c_str(),
              jpath(p, {"pso_cache_selftest"})->dump(0).c_str());
}

// Synchronous staging helpers: exact round-trip at unaligned offsets, the no-transition path for an
// UPLOAD-heap source (GENERIC_READ already includes COPY_SOURCE), and range validation.
VI_TEST(gpu_upload_readback_helpers) {
  auto dev = device_or_skip();
  ID3D12Device* d = dev->d3d();
  constexpr uint64_t kSize = 65536 + 12;
  ComPtr<ID3D12Resource> buf = create_buffer(d, kSize, heap_properties(D3D12_HEAP_TYPE_DEFAULT),
                                             D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_NONE, L"test.helpers");
  std::vector<std::byte> a(4000), b(100);
  for (size_t i = 0; i < a.size(); ++i) a[i] = static_cast<std::byte>((i * 131u + 7u) & 0xFF);
  for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<std::byte>((i * 17u + 200u) & 0xFF);
  upload_buffer(*dev, buf.Get(), 100, a);
  upload_buffer(*dev, buf.Get(), 0, b);
  upload_buffer(*dev, buf.Get(), kSize - b.size(), b);  // last byte of the buffer
  const auto head = readback_buffer(*dev, buf.Get(), 0, 4100);
  VI_REQUIRE(head.size() == 4100);
  VI_CHECK(std::memcmp(head.data(), b.data(), b.size()) == 0);
  VI_CHECK(std::memcmp(head.data() + 100, a.data(), a.size()) == 0);
  const auto mid = readback_buffer(*dev, buf.Get(), 1234, 777);  // unaligned sub-range
  VI_CHECK(std::memcmp(mid.data(), a.data() + (1234 - 100), mid.size()) == 0);
  const auto tail = readback_buffer(*dev, buf.Get(), kSize - b.size(), b.size());
  VI_CHECK(std::memcmp(tail.data(), b.data(), b.size()) == 0);

  // UPLOAD heap source in GENERIC_READ: copied without any barrier.
  ComPtr<ID3D12Resource> up = create_buffer(d, a.size(), heap_properties(D3D12_HEAP_TYPE_UPLOAD),
                                            D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, L"test.up");
  void* p = nullptr;
  const D3D12_RANGE no_read{0, 0};
  VI_REQUIRE(SUCCEEDED(up->Map(0, &no_read, &p)));
  std::memcpy(p, a.data(), a.size());
  up->Unmap(0, nullptr);
  const auto from_upload = readback_buffer(*dev, up.Get(), 0, a.size(), D3D12_RESOURCE_STATE_GENERIC_READ);
  VI_CHECK(std::memcmp(from_upload.data(), a.data(), a.size()) == 0);

  // Out-of-range requests are rejected on the CPU instead of faulting the GPU.
  int rejected = 0;
  try { (void)readback_buffer(*dev, buf.Get(), kSize - 3, 4); } catch (const std::out_of_range&) { ++rejected; }
  try { (void)readback_buffer(*dev, buf.Get(), kSize + 1, 0); } catch (const std::out_of_range&) { ++rejected; }
  try { (void)readback_buffer(*dev, buf.Get(), 8, ~uint64_t{0}); } catch (const std::out_of_range&) { ++rejected; }
  try { upload_buffer(*dev, buf.Get(), kSize - 50, b); } catch (const std::out_of_range&) { ++rejected; }
  VI_CHECK_EQ(rejected, 4);
  expect_no_validation_errors(*dev);
}

VI_TEST(gpu_shader_model_verified_by_execution) {
  auto dev = device_or_skip();
  const vi::json::Value v = verify_shader_models(*dev);
  std::printf("SHADER_MODEL_VERIFICATION %s\n", v.dump(0).c_str());
  const vi::json::Value* list = v.find("variants");
  VI_REQUIRE(list != nullptr && list->is_array());
  // Every variant at or below the reported HighestShaderModel must create a PSO and compute exactly.
  for (const vi::json::Value& e : *std::get<std::shared_ptr<vi::json::Array>>(list->storage())) {
    const std::string result = jstr(e.find("result"));
    VI_CHECK(result == "executed_ok" || result == "above_reported");
    if (result != "executed_ok" && result != "above_reported")
      std::printf("  FAILED %s: %s %s\n", jstr(e.find("profile")).c_str(), result.c_str(),
                  jstr(e.find("hresult")).c_str());
  }
  // SM 6.6 (what every built-in kernel uses) must always execute.
  VI_CHECK(jstr(v.find("highest_verified_by_execution")) != "none");
  const std::string reported = jstr(v.find("reported_highest"));
  if (reported == "6.6" || reported == "6.8" || reported == "6.9" || reported == "6.10")
    VI_CHECK_EQ(jstr(v.find("highest_verified_by_execution")), reported);
  expect_no_validation_errors(*dev);
}
