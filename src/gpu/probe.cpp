#include "vi/gpu/probe.h"

#include <filesystem>
#include <system_error>

#include "vi/core/log.h"
#include "vi/gpu/caps.h"
#include "vi/gpu/device.h"
#include "vi/gpu/kernels.h"
#include "vi/gpu/microbench.h"
#include "vi/gpu/pso_cache.h"
#include "vi/gpu/uma_allocator.h"

namespace vi::gpu {

vi::json::Value probe_gpu(bool run_benchmarks) {
  vi::json::Value r;
  r["ok"] = false;
  try {
    std::unique_ptr<Device> dev = Device::create(DeviceOptions::from_env());
    r["runtime"] = dev->runtime().to_json();
    r["adapter"] = dev->adapter_info().to_json();
    r["device_feature_level"] = feature_level_string(dev->feature_level());
    r["caps"] = query_caps(dev->d3d(), dev->adapter());

    const UmaAllocator alloc(dev->d3d(), query_memory_architecture(dev->d3d()));
    r["uma_strategy"] = alloc.describe();
    r["shader_model_verification"] = verify_shader_models(*dev);

    std::error_code ec;
    std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
    if (ec) dir = std::filesystem::current_path(ec);
    r["pso_cache_selftest"] = pso_cache_selftest(*dev, dir / "vi_gpu_probe");

    if (run_benchmarks) r["microbench"] = run_microbench(*dev);

    r["validation_errors"] = dev->validation_error_count();
    r["device_removed_reason"] = hr_string(dev->removed_reason());
    r["ok"] = SUCCEEDED(dev->removed_reason());
  } catch (const NoAdapterError& e) {
    r["no_hardware_adapter"] = true;
    r["error"] = e.what();
  } catch (const std::exception& e) {
    r["error"] = e.what();
    VI_WARN("probe_gpu failed: %s", e.what());
  }
  return r;
}

}  // namespace vi::gpu
