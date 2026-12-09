#pragma once
// Shared helpers for vi_gpu tests.
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <variant>

#include "vi/core/json.h"
#include "vi/core/test.h"
#include "vi/gpu/device.h"

namespace vi::gpu::test {

// Creates the device (DeviceOptions::from_env) or skips the test when no hardware adapter exists.
inline std::unique_ptr<Device> device_or_skip() {
  try {
    return Device::create();
  } catch (const NoAdapterError& e) {
    VI_SKIP(std::string("no hardware D3D12 adapter: ") + e.what());
  }
}

inline const vi::json::Value* jpath(const vi::json::Value& v, std::initializer_list<const char*> keys) {
  const vi::json::Value* cur = &v;
  for (const char* k : keys) {
    if (!cur) return nullptr;
    cur = cur->find(k);
  }
  return cur;
}

inline bool jbool(const vi::json::Value* v, bool fallback = false) {
  if (!v) return fallback;
  if (const bool* b = std::get_if<bool>(&v->storage())) return *b;
  return fallback;
}

inline std::string jstr(const vi::json::Value* v) {
  if (!v) return {};
  if (const std::string* s = std::get_if<std::string>(&v->storage())) return *s;
  return {};
}

inline double jnum(const vi::json::Value* v, double fallback = -1.0) {
  if (!v) return fallback;
  const auto& s = v->storage();
  if (const double* d = std::get_if<double>(&s)) return *d;
  if (const int64_t* i = std::get_if<int64_t>(&s)) return static_cast<double>(*i);
  if (const uint64_t* u = std::get_if<uint64_t>(&s)) return static_cast<double>(*u);
  return fallback;
}

inline uint64_t juint(const vi::json::Value* v, uint64_t fallback = 0) {
  if (!v) return fallback;
  const auto& s = v->storage();
  if (const uint64_t* u = std::get_if<uint64_t>(&s)) return *u;
  if (const int64_t* i = std::get_if<int64_t>(&s)) return *i >= 0 ? static_cast<uint64_t>(*i) : fallback;
  return fallback;
}

// Debug-layer errors seen so far must be zero (only meaningful with VI_D3D12_DEBUG=1 AND a loadable debug
// layer: on the target the Agility d3d12SDKLayers.dll fails with DXGI_ERROR_SDK_COMPONENT_MISSING, in which
// case the count is trivially 0 - say so instead of passing silently).
inline void expect_no_validation_errors(const Device& dev) {
  const RuntimeInfo& rt = dev.runtime();
  if (rt.debug_layer_requested && !rt.info_queue_callback) {
    static bool noted = false;
    if (!noted) {
      noted = true;
      std::printf("  NOTE: debug layer requested but not active (%s): validation-error checks are vacuous\n",
                  rt.debug_layer_error.empty() ? "no ID3D12InfoQueue1 callback" : rt.debug_layer_error.c_str());
    }
  }
  VI_CHECK_EQ(dev.validation_error_count(), 0u);
  VI_CHECK(SUCCEEDED(dev.removed_reason()));
}

}  // namespace vi::gpu::test
