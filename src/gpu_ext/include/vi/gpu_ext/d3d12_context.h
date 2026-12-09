#pragma once
// Minimal D3D12 device owned by vi_gpu_ext. Deliberately independent of vi_gpu so this component can be
// built and tested in isolation: DXGI 1.6 high-performance adapter (the Arc 140V on the target machine;
// it is the only hardware adapter), first hardware adapter that accepts the requested feature level.
//
// Executables that use this must invoke VI_D3D12_AGILITY_SDK_EXPORTS() once (vi/core/d3d12_agility.h)
// and call vi_copy_runtime_dlls(<target>) so the Agility SDK D3D12Core.dll is picked up from .\D3D12\.
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <expected>
#include <string>

#include "vi/core/json.h"

namespace vi::gpu_ext {

struct D3D12Context {
  Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  std::string adapter_name;  // UTF-8 DXGI_ADAPTER_DESC1::Description
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  LUID luid{};
  uint64_t dedicated_video_memory = 0;
  uint64_t shared_system_memory = 0;
  D3D_FEATURE_LEVEL max_feature_level{};
  // Full path of the D3D12Core.dll mapped into the process after device creation: <exe>\D3D12\ means
  // the Agility SDK redist is active, System32 means the OS runtime was used.
  std::string d3d12core_path;
  // Opt-in validation: VI_GPU_EXT_D3D12_DEBUG=1 enables the D3D12 debug layer before device creation and
  // forwards its WARNING/ERROR/CORRUPTION messages to VI_WARN / VI_ERROR (ID3D12InfoQueue1 callback).
  bool debug_layer = false;
  uint32_t debug_message_cookie = 0;

  json::Value describe() const;
};

// Number of ERROR/CORRUPTION messages the debug layer reported so far in this process (0 when disabled).
uint32_t d3d12_debug_error_count();

// Creates factory + adapter + device. Returns a human-readable error on failure.
std::expected<D3D12Context, std::string> create_d3d12_context(D3D_FEATURE_LEVEL min_level = D3D_FEATURE_LEVEL_12_0);

std::string feature_level_string(D3D_FEATURE_LEVEL fl);

}  // namespace vi::gpu_ext
