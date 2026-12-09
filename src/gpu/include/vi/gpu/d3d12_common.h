#pragma once
// Common D3D12/DXGI includes, COM smart pointer alias and HRESULT error handling for vi_gpu.
//
// The Agility SDK include directory (vi::agility_sdk) must win over the Windows SDK's um/d3d12.h; the
// static_assert below proves at compile time that the pinned Agility header is the one in use.
#include <windows.h>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

#include "vi/core/win.h"

#ifndef VI_D3D12_SDK_VERSION
#error "VI_D3D12_SDK_VERSION undefined: link against vi::agility_sdk"
#endif
static_assert(D3D12_SDK_VERSION == VI_D3D12_SDK_VERSION,
              "d3d12.h is not the pinned Agility SDK header (include order problem)");

namespace vi::gpu {

using Microsoft::WRL::ComPtr;

// Thrown by vi_gpu for unrecoverable D3D12/DXGI failures (creation, submission, device removal).
class GpuError : public std::runtime_error {
 public:
  GpuError(const std::string& what, HRESULT hr) : std::runtime_error(what), hr_(hr) {}
  HRESULT hr() const { return hr_; }

 private:
  HRESULT hr_;
};

// Thrown by Device::create when no hardware adapter can create a D3D12 device (tests VI_SKIP on it).
class NoAdapterError : public GpuError {
 public:
  using GpuError::GpuError;
};

std::string hr_string(HRESULT hr);
[[noreturn]] void throw_hr(HRESULT hr, const char* expr, const char* file, int line);

// UTF-8 <-> UTF-16 now live in vi_core (vi/core/win.h); re-exported so vi::gpu::to_utf8 keeps working.
using ::vi::to_utf8;
using ::vi::to_wide;

// "12_2", "12_1", ... for D3D_FEATURE_LEVEL.
std::string feature_level_string(D3D_FEATURE_LEVEL fl);
// "6.8" for D3D_SHADER_MODEL_6_8 (0x68).
std::string shader_model_string(D3D_SHADER_MODEL sm);

}  // namespace vi::gpu

#define VI_GPU_CHECK(expr)                                                     \
  do {                                                                         \
    const HRESULT vi_gpu_hr_ = (expr);                                         \
    if (FAILED(vi_gpu_hr_)) ::vi::gpu::throw_hr(vi_gpu_hr_, #expr, __FILE__, __LINE__); \
  } while (0)
