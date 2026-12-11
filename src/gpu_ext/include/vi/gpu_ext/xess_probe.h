#pragma once
// Intel XeSS 3 SDK probe (XeSS-SR, XeSS-FG swap chain, XeLL). All SDK DLLs are loaded dynamically from
// the executable directory (LoadLibraryExW + GetProcAddress with the exact names declared in the SDK
// headers); nothing links an XeSS import library, so a missing DLL degrades to {"dll_present": false}.
#include <d3d12.h>

#include <cstdint>

#include "vi/core/json.h"

namespace vi::gpu_ext {

struct XessProbeOptions {
  uint32_t output_width = 1920;   // native panel of the target machine
  uint32_t output_height = 1200;
  // Also run xessD3D12Init (allocates internal resources + JITs the XeSS kernels) for one preset to
  // prove the full SR initialization path works on this driver. Context create/destroy always runs.
  bool init_sr_context = true;
};

// `device` may be null: a private device is then created with create_d3d12_context().
// Output: {"available", "sdk_dir_dlls": [...], "device_error"?, "sr": {...}, "fg": {...}, "xell": {...}};
// built without the XeSS SDK headers: {"available": false, "reason"}.
json::Value probe_xess(ID3D12Device* device, const XessProbeOptions& opt = {});

}  // namespace vi::gpu_ext
