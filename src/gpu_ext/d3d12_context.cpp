#include "vi/gpu_ext/d3d12_context.h"

#include <d3d12sdklayers.h>

#include <atomic>
#include <cstdio>
#include <iterator>

#include "vi/core/log.h"
#include "win_util.h"

namespace vi::gpu_ext {

using Microsoft::WRL::ComPtr;

namespace {

std::atomic<uint32_t> g_debug_errors{0};

bool debug_layer_requested() {
  char buf[8] = {};
  const DWORD n = GetEnvironmentVariableA("VI_GPU_EXT_D3D12_DEBUG", buf, sizeof buf);
  return n > 0 && n < sizeof buf && buf[0] == '1';
}

void __stdcall debug_message_cb(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
                                LPCSTR description, void*) {
  if (severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
    g_debug_errors.fetch_add(1, std::memory_order_relaxed);
    VI_ERROR("D3D12 debug layer [id %d]: %s", static_cast<int>(id), description ? description : "");
  } else if (severity == D3D12_MESSAGE_SEVERITY_WARNING) {
    VI_WARN("D3D12 debug layer [id %d]: %s", static_cast<int>(id), description ? description : "");
  }
}

}  // namespace

uint32_t d3d12_debug_error_count() { return g_debug_errors.load(std::memory_order_relaxed); }

std::string feature_level_string(D3D_FEATURE_LEVEL fl) {
  char buf[32];
  const unsigned v = static_cast<unsigned>(fl);
  std::snprintf(buf, sizeof buf, "%u_%u", (v >> 12) & 0xF, (v >> 8) & 0xF);
  return buf;
}

json::Value D3D12Context::describe() const {
  json::Value v;
  v["adapter"] = adapter_name;
  char id[16];
  std::snprintf(id, sizeof id, "0x%04X", vendor_id);
  v["vendor_id"] = std::string(id);
  std::snprintf(id, sizeof id, "0x%04X", device_id);
  v["device_id"] = std::string(id);
  char luid_s[40];
  std::snprintf(luid_s, sizeof luid_s, "%08lX:%08lX", static_cast<unsigned long>(luid.HighPart),
                static_cast<unsigned long>(luid.LowPart));
  v["luid"] = std::string(luid_s);
  v["dedicated_video_memory"] = dedicated_video_memory;
  v["shared_system_memory"] = shared_system_memory;
  v["max_feature_level"] = feature_level_string(max_feature_level);
  v["d3d12core_path"] = d3d12core_path;
  v["debug_layer"] = debug_layer;
  return v;
}

std::expected<D3D12Context, std::string> create_d3d12_context(D3D_FEATURE_LEVEL min_level) {
  D3D12Context ctx;
  if (debug_layer_requested()) {
    // Must precede device creation; affects every device created afterwards in this process.
    ComPtr<ID3D12Debug> dbg;
    const HRESULT dhr = D3D12GetDebugInterface(IID_PPV_ARGS(&dbg));
    if (SUCCEEDED(dhr)) {
      dbg->EnableDebugLayer();
      ctx.debug_layer = true;
    } else {
      VI_WARN("gpu_ext: VI_GPU_EXT_D3D12_DEBUG=1 but D3D12GetDebugInterface failed: %s", detail::hr_string(dhr).c_str());
    }
  }
  HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&ctx.factory));
  if (FAILED(hr)) return std::unexpected("CreateDXGIFactory2(IDXGIFactory6) failed: " + detail::hr_string(hr));

  std::string last_error = "no hardware DXGI adapter found";
  for (UINT i = 0;; ++i) {
    ComPtr<IDXGIAdapter1> adapter;
    hr = ctx.factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    if (hr == DXGI_ERROR_NOT_FOUND) break;
    if (FAILED(hr)) return std::unexpected("EnumAdapterByGpuPreference failed: " + detail::hr_string(hr));
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc))) continue;
    if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;  // WARP / Basic Render Driver

    ComPtr<ID3D12Device> device;
    hr = D3D12CreateDevice(adapter.Get(), min_level, IID_PPV_ARGS(&device));
    if (FAILED(hr)) {
      last_error = "D3D12CreateDevice(" + detail::narrow(desc.Description) + ") failed: " + detail::hr_string(hr);
      continue;
    }
    ctx.adapter = adapter;
    ctx.device = device;
    ctx.adapter_name = detail::narrow(desc.Description);
    ctx.vendor_id = desc.VendorId;
    ctx.device_id = desc.DeviceId;
    ctx.luid = desc.AdapterLuid;
    ctx.dedicated_video_memory = desc.DedicatedVideoMemory;
    ctx.shared_system_memory = desc.SharedSystemMemory;

    static const D3D_FEATURE_LEVEL kLevels[] = {D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_2};
    D3D12_FEATURE_DATA_FEATURE_LEVELS fl{};
    fl.NumFeatureLevels = static_cast<UINT>(std::size(kLevels));
    fl.pFeatureLevelsRequested = kLevels;
    ctx.max_feature_level = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof fl))
                                ? fl.MaxSupportedFeatureLevel
                                : min_level;

    if (ctx.debug_layer) {
      ComPtr<ID3D12InfoQueue1> iq;
      DWORD cookie = 0;
      if (SUCCEEDED(device.As(&iq)) &&
          SUCCEEDED(iq->RegisterMessageCallback(&debug_message_cb, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie)))
        ctx.debug_message_cookie = cookie;  // lives as long as the device; no explicit unregister needed
      else
        VI_WARN("gpu_ext: ID3D12InfoQueue1 callback unavailable; debug messages go to the debugger only");
    }
    if (HMODULE core = GetModuleHandleW(L"D3D12Core.dll")) {
      wchar_t path[MAX_PATH * 2] = {};
      const DWORD n = GetModuleFileNameW(core, path, static_cast<DWORD>(std::size(path)));
      if (n > 0 && n < std::size(path)) ctx.d3d12core_path = detail::narrow(path);
    }
    VI_INFO("gpu_ext: D3D12 device on '%s' (FL %s, D3D12Core=%s)", ctx.adapter_name.c_str(),
            feature_level_string(ctx.max_feature_level).c_str(), ctx.d3d12core_path.c_str());
    return ctx;
  }
  return std::unexpected(last_error);
}

}  // namespace vi::gpu_ext
