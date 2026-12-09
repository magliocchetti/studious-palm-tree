#include "vi/gpu_ext/xess_probe.h"

#include <dxgi1_6.h>

#include <cstdio>
#include <optional>
#include <string>
#include <utility>

#include "vi/core/log.h"
#include "vi/core/timer.h"
#include "vi/gpu_ext/d3d12_context.h"
#include "win_util.h"

#if defined(VI_GPU_EXT_HAVE_XESS)
// d3d12.h / dxgi1_6.h are already included above, so the include guards make the SDK headers' own
// includes (xefg_swapchain_d3d12.h includes them inside its extern "C" block) no-ops.
#include <xell/xell.h>
#include <xell/xell_d3d12.h>
#include <xess/xess.h>
#include <xess/xess_d3d12.h>
#include <xess_fg/xefg_swapchain.h>
#include <xess_fg/xefg_swapchain_d3d12.h>
#endif

namespace vi::gpu_ext {

#if defined(VI_GPU_EXT_HAVE_XESS)
namespace {

using detail::LoadedModule;

#define VI_CASE(x) \
  case x:          \
    return #x;

const char* xess_result_name(xess_result_t r) {
  switch (r) {
    VI_CASE(XESS_RESULT_WARNING_NONEXISTING_FOLDER)
    VI_CASE(XESS_RESULT_WARNING_OLD_DRIVER)
    VI_CASE(XESS_RESULT_SUCCESS)
    VI_CASE(XESS_RESULT_ERROR_UNSUPPORTED_DEVICE)
    VI_CASE(XESS_RESULT_ERROR_UNSUPPORTED_DRIVER)
    VI_CASE(XESS_RESULT_ERROR_UNINITIALIZED)
    VI_CASE(XESS_RESULT_ERROR_INVALID_ARGUMENT)
    VI_CASE(XESS_RESULT_ERROR_DEVICE_OUT_OF_MEMORY)
    VI_CASE(XESS_RESULT_ERROR_DEVICE)
    VI_CASE(XESS_RESULT_ERROR_NOT_IMPLEMENTED)
    VI_CASE(XESS_RESULT_ERROR_INVALID_CONTEXT)
    VI_CASE(XESS_RESULT_ERROR_OPERATION_IN_PROGRESS)
    VI_CASE(XESS_RESULT_ERROR_UNSUPPORTED)
    VI_CASE(XESS_RESULT_ERROR_CANT_LOAD_LIBRARY)
    VI_CASE(XESS_RESULT_ERROR_WRONG_CALL_ORDER)
    VI_CASE(XESS_RESULT_ERROR_UNKNOWN)
  }
  return "XESS_RESULT_<unrecognized>";
}

const char* xell_result_name(xell_result_t r) {
  switch (r) {
    VI_CASE(XELL_RESULT_SUCCESS)
    VI_CASE(XELL_RESULT_ERROR_UNSUPPORTED_DEVICE)
    VI_CASE(XELL_RESULT_ERROR_UNSUPPORTED_DRIVER)
    VI_CASE(XELL_RESULT_ERROR_UNINITIALIZED)
    VI_CASE(XELL_RESULT_ERROR_INVALID_ARGUMENT)
    VI_CASE(XELL_RESULT_ERROR_DEVICE)
    VI_CASE(XELL_RESULT_ERROR_NOT_IMPLEMENTED)
    VI_CASE(XELL_RESULT_ERROR_INVALID_CONTEXT)
    VI_CASE(XELL_RESULT_ERROR_UNSUPPORTED)
    VI_CASE(XELL_RESULT_ERROR_UNKNOWN)
  }
  return "XELL_RESULT_<unrecognized>";
}

const char* xefg_result_name(xefg_swapchain_result_t r) {
  switch (r) {
    VI_CASE(XEFG_SWAPCHAIN_RESULT_WARNING_OLD_DRIVER)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_WARNING_TOO_FEW_FRAMES)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_WARNING_FRAMES_ID_MISMATCH)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_WARNING_MISSING_PRESENT_STATUS)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_WARNING_RESOURCE_SIZES_MISMATCH)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_SUCCESS)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DEVICE)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED_DRIVER)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_UNINITIALIZED)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_ARGUMENT)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE_OUT_OF_MEMORY)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_DEVICE)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_NOT_IMPLEMENTED)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_CONTEXT)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_OPERATION_IN_PROGRESS)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_UNSUPPORTED)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_CANT_LOAD_LIBRARY)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_MISMATCH_INPUT_RESOURCES)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_INCORRECT_OUTPUT_RESOURCES)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_INCORRECT_INPUT_RESOURCES)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_UNSUPPORTED)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_LATENCY_REDUCTION_FUNCTION_MISSING)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_HRESULT_FAILURE)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_DXGI_INVALID_CALL)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_POINTER_STILL_IN_USE)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_INVALID_DESCRIPTOR_HEAP)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_WRONG_CALL_ORDER)
    VI_CASE(XEFG_SWAPCHAIN_RESULT_ERROR_UNKNOWN)
  }
  return "XEFG_SWAPCHAIN_RESULT_<unrecognized>";
}
#undef VI_CASE

template <class R>
json::Value result_json(R r, const char* name) {
  json::Value v;
  v["code"] = static_cast<int>(r);
  v["name"] = name;
  return v;
}
json::Value rj(xess_result_t r) { return result_json(r, xess_result_name(r)); }
json::Value rj(xell_result_t r) { return result_json(r, xell_result_name(r)); }
json::Value rj(xefg_swapchain_result_t r) { return result_json(r, xefg_result_name(r)); }

// All three SDKs use major.minor.patch + reserved, 16 bit each.
template <class V>
std::string ver3(const V& v) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%u.%u.%u", v.major, v.minor, v.patch);
  return buf;
}

json::Value res2d(uint32_t x, uint32_t y) {
  json::Value v;
  v["width"] = x;
  v["height"] = y;
  return v;
}

json::Value module_json(const LoadedModule& m, const wchar_t* name) {
  json::Value v;
  v["name"] = detail::narrow(name);
  v["loaded"] = m.loaded();
  if (m.loaded()) {
    v["loaded_from"] = detail::narrow(m.path.native());
    const detail::FileVersion fv = detail::file_version(m.path);
    if (fv.ok) {
      v["file_version"] = fv.file_string();
      v["product_version"] = fv.product_string();
    }
  } else {
    v["load_error"] = detail::hr_string(HRESULT_FROM_WIN32(m.error));
  }
  return v;
}

// Resolves an export by its header name; records it in `missing` when absent.
template <class Fn>
Fn need(const LoadedModule& m, const char* name, json::Value& missing) {
  Fn f = m.proc<Fn>(name);
  if (!f) missing.push(name);
  return f;
}

void xess_log_cb(const char* message, xess_logging_level_t level) {
  if (level >= XESS_LOGGING_LEVEL_WARNING) VI_WARN("XeSS-SR: %s", message ? message : "");
}
void xell_log_cb(const char* message, xell_logging_level_t level) {
  if (level >= XELL_LOGGING_LEVEL_WARNING) VI_WARN("XeLL: %s", message ? message : "");
}
void xefg_log_cb(const char* message, xefg_swapchain_logging_level_t level, void*) {
  if (level >= XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING) VI_WARN("XeSS-FG: %s", message ? message : "");
}

struct Preset {
  xess_quality_settings_t q;
  const char* name;
  double documented_scale;  // doc/xess_sr_developer_guide_english.md, "Resolution scaling (fixed)" (XeSS >= 1.3)
};
// Every xess_quality_settings_t enumerator declared in xess.h (3.0.2).
constexpr Preset kPresets[] = {
    {XESS_QUALITY_SETTING_ULTRA_PERFORMANCE, "ULTRA_PERFORMANCE", 3.0},
    {XESS_QUALITY_SETTING_PERFORMANCE, "PERFORMANCE", 2.3},
    {XESS_QUALITY_SETTING_BALANCED, "BALANCED", 2.0},
    {XESS_QUALITY_SETTING_QUALITY, "QUALITY", 1.7},
    {XESS_QUALITY_SETTING_ULTRA_QUALITY, "ULTRA_QUALITY", 1.5},
    {XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS, "ULTRA_QUALITY_PLUS", 1.3},
    {XESS_QUALITY_SETTING_AA, "AA", 1.0},
};

// ------------------------------------------------------------------------------------------------
// XeSS-SR
// ------------------------------------------------------------------------------------------------
json::Value probe_sr(ID3D12Device* dev, const XessProbeOptions& opt) {
  json::Value sr;
  const wchar_t* kDll = L"libxess.dll";
  const LoadedModule& m = detail::load_pinned_module(kDll);
  sr["dll_present"] = m.loaded();
  sr["dll"] = module_json(m, kDll);
  if (!m.loaded()) return sr;

  json::Value missing = json::Value::array();
  auto pGetVersion = need<decltype(&xessGetVersion)>(m, "xessGetVersion", missing);
  auto pCreate = need<decltype(&xessD3D12CreateContext)>(m, "xessD3D12CreateContext", missing);
  auto pDestroy = need<decltype(&xessDestroyContext)>(m, "xessDestroyContext", missing);
  auto pIsOptimal = need<decltype(&xessIsOptimalDriver)>(m, "xessIsOptimalDriver", missing);
  auto pXeFX = need<decltype(&xessGetIntelXeFXVersion)>(m, "xessGetIntelXeFXVersion", missing);
  auto pOptimal = need<decltype(&xessGetOptimalInputResolution)>(m, "xessGetOptimalInputResolution", missing);
  auto pProps = need<decltype(&xessGetProperties)>(m, "xessGetProperties", missing);
  auto pInit = need<decltype(&xessD3D12Init)>(m, "xessD3D12Init", missing);
  auto pGetInit = need<decltype(&xessD3D12GetInitParams)>(m, "xessD3D12GetInitParams", missing);
  auto pSetLog = need<decltype(&xessSetLoggingCallback)>(m, "xessSetLoggingCallback", missing);
  sr["missing_exports"] = missing;
  if (!pGetVersion || !pCreate || !pDestroy) return sr;

  xess_version_t ver{};
  const xess_result_t vr = pGetVersion(&ver);
  sr["get_version_result"] = rj(vr);
  if (vr == XESS_RESULT_SUCCESS) sr["version"] = ver3(ver);

  if (!dev) {
    sr["context"] = "not attempted: no D3D12 device";
    return sr;
  }

  xess_context_handle_t ctx = nullptr;
  const xess_result_t cr = pCreate(dev, &ctx);
  sr["create_context_result"] = rj(cr);
  sr["context_created"] = (cr >= XESS_RESULT_SUCCESS && ctx != nullptr);
  if (cr < XESS_RESULT_SUCCESS || !ctx) return sr;

  // Destroys the context on every exit path; finish() also records the result on the normal path
  // (it must run before `sr` is returned, i.e. before the guard's destructor would).
  struct CtxGuard {
    decltype(&xessDestroyContext) destroy;
    xess_context_handle_t ctx;
    void finish(json::Value& out) {
      out["destroy_context_result"] = rj(destroy(std::exchange(ctx, nullptr)));
    }
    ~CtxGuard() {
      if (ctx) destroy(ctx);
    }
  } guard{pDestroy, ctx};

  if (pSetLog) pSetLog(ctx, XESS_LOGGING_LEVEL_WARNING, &xess_log_cb);
  if (pIsOptimal) {
    const xess_result_t r = pIsOptimal(ctx);
    sr["is_optimal_driver_result"] = rj(r);
    sr["driver_is_optimal"] = (r == XESS_RESULT_SUCCESS);
  }
  if (pXeFX) {
    xess_version_t fx{};
    const xess_result_t r = pXeFX(ctx, &fx);
    sr["xefx_version_result"] = rj(r);
    if (r == XESS_RESULT_SUCCESS) sr["xefx_version"] = ver3(fx);
  }

  const xess_2d_t out_res{opt.output_width, opt.output_height};
  sr["output_resolution"] = res2d(out_res.x, out_res.y);
  if (pOptimal) {
    json::Value presets = json::Value::array();
    for (const Preset& p : kPresets) {
      json::Value e;
      e["preset"] = p.name;
      e["enum_value"] = static_cast<int>(p.q);
      xess_2d_t o{}, mn{}, mx{};
      const xess_result_t r = pOptimal(ctx, &out_res, p.q, &o, &mn, &mx);
      e["result"] = rj(r);
      if (r == XESS_RESULT_SUCCESS) {
        e["optimal"] = res2d(o.x, o.y);
        e["min"] = res2d(mn.x, mn.y);
        e["max"] = res2d(mx.x, mx.y);
        e["scale_x"] = o.x ? static_cast<double>(out_res.x) / o.x : 0.0;
        e["scale_y"] = o.y ? static_cast<double>(out_res.y) / o.y : 0.0;
      }
      e["documented_scale"] = p.documented_scale;
      presets.push(std::move(e));
    }
    sr["presets"] = std::move(presets);
  }
  if (pProps) {
    xess_properties_t props{};
    const xess_result_t r = pProps(ctx, &out_res, &props);
    json::Value pj;
    pj["result"] = rj(r);
    if (r == XESS_RESULT_SUCCESS) {
      pj["required_descriptor_count"] = props.requiredDescriptorCount;
      pj["temp_buffer_heap_size"] = props.tempBufferHeapSize;
      pj["temp_texture_heap_size"] = props.tempTextureHeapSize;
    }
    sr["properties"] = std::move(pj);
  }

  if (opt.init_sr_context && pInit) {
    // Full init (resource allocation + kernel JIT) for BALANCED at the output resolution. Blocking;
    // the context is not executed afterwards so no input textures are required.
    json::Value ij;
    xess_d3d12_init_params_t ip{};
    ip.outputResolution = out_res;
    ip.qualitySetting = XESS_QUALITY_SETTING_BALANCED;
    ip.initFlags = XESS_INIT_FLAG_NONE;
    ip.creationNodeMask = 0;  // single-adapter: 0 as in the SDK sample
    ip.visibleNodeMask = 0;
    ij["quality"] = "BALANCED";
    vi::Stopwatch sw;
    const xess_result_t r = pInit(ctx, &ip);
    ij["seconds"] = sw.elapsed_ms() / 1000.0;  // informational only (includes JIT)
    ij["result"] = rj(r);
    ij["ok"] = (r >= XESS_RESULT_SUCCESS);
    if (r >= XESS_RESULT_SUCCESS && pGetInit) {
      xess_d3d12_init_params_t back{};
      const xess_result_t gr = pGetInit(ctx, &back);
      ij["get_init_params_result"] = rj(gr);
      if (gr == XESS_RESULT_SUCCESS) {
        ij["readback_output"] = res2d(back.outputResolution.x, back.outputResolution.y);
        ij["readback_quality"] = static_cast<int>(back.qualitySetting);
      }
    }
    sr["init"] = std::move(ij);
  }
  guard.finish(sr);
  return sr;
}

// ------------------------------------------------------------------------------------------------
// XeSS-FG (swap chain proxy). Context creation is headless; initialization needs a real swap chain.
// ------------------------------------------------------------------------------------------------
json::Value probe_fg(ID3D12Device* dev, const XessProbeOptions& opt) {
  json::Value fg;
  const wchar_t* kDll = L"libxess_fg.dll";
  const LoadedModule& m = detail::load_pinned_module(kDll);
  fg["dll_present"] = m.loaded();
  fg["dll"] = module_json(m, kDll);
  if (!m.loaded()) return fg;

  json::Value missing = json::Value::array();
  auto pGetVersion = need<decltype(&xefgSwapChainGetVersion)>(m, "xefgSwapChainGetVersion", missing);
  auto pCreate = need<decltype(&xefgSwapChainD3D12CreateContext)>(m, "xefgSwapChainD3D12CreateContext", missing);
  auto pDestroy = need<decltype(&xefgSwapChainDestroy)>(m, "xefgSwapChainDestroy", missing);
  auto pGetProps = need<decltype(&xefgSwapChainGetProperties)>(m, "xefgSwapChainGetProperties", missing);
  auto pD3D12Props = need<decltype(&xefgSwapChainD3D12GetProperties)>(m, "xefgSwapChainD3D12GetProperties", missing);
  auto pSetLog = need<decltype(&xefgSwapChainSetLoggingCallback)>(m, "xefgSwapChainSetLoggingCallback", missing);
  fg["missing_exports"] = missing;
  if (!pGetVersion || !pCreate || !pDestroy) return fg;

  xefg_swapchain_version_t ver{};
  const xefg_swapchain_result_t vr = pGetVersion(&ver);
  fg["get_version_result"] = rj(vr);
  if (vr == XEFG_SWAPCHAIN_RESULT_SUCCESS) fg["version"] = ver3(ver);

  fg["swapchain_init"] =
      "requires swapchain: xefgSwapChainD3D12InitFromSwapChain / InitFromSwapChainDesc need an "
      "IDXGISwapChain (or HWND + DXGI_SWAP_CHAIN_DESC1) and the presenting command queue; not attempted "
      "headless";
  if (!dev) {
    fg["context"] = "not attempted: no D3D12 device";
    return fg;
  }

  xefg_swapchain_handle_t h = nullptr;
  const xefg_swapchain_result_t cr = pCreate(dev, &h);
  fg["create_context_result"] = rj(cr);
  fg["context_created"] = (cr >= XEFG_SWAPCHAIN_RESULT_SUCCESS && h != nullptr);
  if (cr < XEFG_SWAPCHAIN_RESULT_SUCCESS || !h) return fg;

  struct Guard {  // see CtxGuard in probe_sr
    decltype(&xefgSwapChainDestroy) destroy;
    xefg_swapchain_handle_t h;
    void finish(json::Value& out) { out["destroy_result"] = rj(destroy(std::exchange(h, nullptr))); }
    ~Guard() {
      if (h) destroy(h);
    }
  } guard{pDestroy, h};

  if (pSetLog) pSetLog(h, XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING, &xefg_log_cb, nullptr);
  if (pGetProps) {
    // Before initialization only maxSupportedInterpolations is reported (xefg_swapchain.h).
    xefg_swapchain_properties_t p{};
    const xefg_swapchain_result_t r = pGetProps(h, &p);
    fg["get_properties_result"] = rj(r);
    if (r == XEFG_SWAPCHAIN_RESULT_SUCCESS) fg["max_supported_interpolations"] = p.maxSupportedInterpolations;
  }
  if (pD3D12Props) {
    // Pre-init sizing query for a hypothetical output-resolution swap chain (documented as callable
    // before the proxy swap chain is initialized).
    xefg_swapchain_d3d12_init_params_t ip{};
    ip.pApplicationSwapChain = nullptr;
    ip.initFlags = XEFG_SWAPCHAIN_INIT_FLAG_NONE;
    ip.maxInterpolatedFrames = XEFG_SWAPCHAIN_USE_MAX_SUPPORTED_INTERPOLATED_FRAMES;
    ip.uiMode = XEFG_SWAPCHAIN_UI_MODE_AUTO;
    xefg_swapchain_properties_t p{};
    const xefg_swapchain_result_t r =
        pD3D12Props(h, &ip, opt.output_width, opt.output_height, DXGI_FORMAT_R8G8B8A8_UNORM, &p);
    json::Value pj;
    pj["result"] = rj(r);
    pj["backbuffer"] = res2d(opt.output_width, opt.output_height);
    if (r == XEFG_SWAPCHAIN_RESULT_SUCCESS) {
      pj["required_descriptor_count"] = p.requiredDescriptorCount;
      pj["temp_buffer_heap_size"] = p.tempBufferHeapSize;
      pj["temp_texture_heap_size"] = p.tempTextureHeapSize;
      pj["constant_buffer_size"] = p.constantBufferSize;
      pj["max_supported_interpolations"] = p.maxSupportedInterpolations;
    }
    fg["d3d12_properties"] = std::move(pj);
  }
  guard.finish(fg);
  return fg;
}

// ------------------------------------------------------------------------------------------------
// XeLL. Context creation is headless; sleep/markers only make sense inside a presenting frame loop.
// ------------------------------------------------------------------------------------------------
json::Value probe_xell(ID3D12Device* dev) {
  json::Value xl;
  const wchar_t* kDll = L"libxell.dll";
  const LoadedModule& m = detail::load_pinned_module(kDll);
  xl["dll_present"] = m.loaded();
  xl["dll"] = module_json(m, kDll);
  if (!m.loaded()) return xl;

  json::Value missing = json::Value::array();
  auto pGetVersion = need<decltype(&xellGetVersion)>(m, "xellGetVersion", missing);
  auto pCreate = need<decltype(&xellD3D12CreateContext)>(m, "xellD3D12CreateContext", missing);
  auto pDestroy = need<decltype(&xellDestroyContext)>(m, "xellDestroyContext", missing);
  auto pGetSleep = need<decltype(&xellGetSleepMode)>(m, "xellGetSleepMode", missing);
  auto pSetLog = need<decltype(&xellSetLoggingCallback)>(m, "xellSetLoggingCallback", missing);
  xl["missing_exports"] = missing;
  if (!pGetVersion || !pCreate || !pDestroy) return xl;

  xell_version_t ver{};
  const xell_result_t vr = pGetVersion(&ver);
  xl["get_version_result"] = rj(vr);
  if (vr == XELL_RESULT_SUCCESS) xl["version"] = ver3(ver);
  xl["latency_markers"] = "not exercised: xellSleep/xellAddMarkerData require a presenting frame loop";
  if (!dev) {
    xl["context"] = "not attempted: no D3D12 device";
    return xl;
  }

  xell_context_handle_t ctx = nullptr;
  const xell_result_t cr = pCreate(dev, &ctx);
  xl["create_context_result"] = rj(cr);
  xl["context_created"] = (cr == XELL_RESULT_SUCCESS && ctx != nullptr);
  if (cr != XELL_RESULT_SUCCESS || !ctx) return xl;

  struct Guard {  // see CtxGuard in probe_sr
    decltype(&xellDestroyContext) destroy;
    xell_context_handle_t ctx;
    void finish(json::Value& out) { out["destroy_result"] = rj(destroy(std::exchange(ctx, nullptr))); }
    ~Guard() {
      if (ctx) destroy(ctx);
    }
  } guard{pDestroy, ctx};

  if (pSetLog) pSetLog(ctx, XELL_LOGGING_LEVEL_WARNING, &xell_log_cb);
  if (pGetSleep) {
    xell_sleep_params_t sp{};
    const xell_result_t r = pGetSleep(ctx, &sp);
    json::Value sj;
    sj["result"] = rj(r);
    if (r == XELL_RESULT_SUCCESS) {
      sj["minimum_interval_us"] = sp.minimumIntervalUs;
      sj["low_latency_mode"] = static_cast<bool>(sp.bLowLatencyMode);
      sj["low_latency_boost"] = static_cast<bool>(sp.bLowLatencyBoost);
    }
    xl["default_sleep_mode"] = std::move(sj);
  }
  guard.finish(xl);
  return xl;
}

}  // namespace
#endif  // VI_GPU_EXT_HAVE_XESS

json::Value probe_xess(ID3D12Device* device, const XessProbeOptions& opt) {
  json::Value out;
#if !defined(VI_GPU_EXT_HAVE_XESS)
  (void)device;
  (void)opt;
  out["available"] = false;
  out["reason"] = "built without XeSS SDK headers (vi::xess target missing)";
  return out;
#else
  out["available"] = true;
  out["sdk_dir_dlls"] = json::Value::array();
  for (const wchar_t* n : {L"libxess.dll", L"libxess_fg.dll", L"libxell.dll", L"libxess_dx11.dll"}) {
    json::Value fi = detail::file_info_json(detail::exe_dir() / n);
    fi["name"] = detail::narrow(n);
    out["sdk_dir_dlls"].push(std::move(fi));
  }

  std::optional<D3D12Context> own;
  if (!device) {
    auto c = create_d3d12_context();
    if (c) {
      own = std::move(*c);
      device = own->device.Get();
    } else {
      out["device_error"] = c.error();
    }
  }
  out["sr"] = probe_sr(device, opt);
  out["fg"] = probe_fg(device, opt);
  out["xell"] = probe_xell(device);
  return out;
#endif
}

}  // namespace vi::gpu_ext
