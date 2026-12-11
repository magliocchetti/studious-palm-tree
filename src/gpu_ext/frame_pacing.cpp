#include "vi/gpu_ext/frame_pacing.h"

#include <windows.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

#include "vi/core/log.h"
#include "vi/core/timer.h"
#include "vi/gpu_ext/d3d12_context.h"
#include "vi/gpu_ext/frame_stats.h"
#include "win_util.h"

namespace vi::gpu_ext {
namespace {

using Microsoft::WRL::ComPtr;
using detail::hr_string;
using detail::UniqueHandle;

constexpr wchar_t kClassName[] = L"VI_GPU_EXT_FramePacing";
constexpr UINT kBufferCount = 3;
constexpr DWORD kWaitableTimeoutMs = 1000;

LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
  switch (msg) {
    case WM_ERASEBKGND:
      return 1;  // the swap chain owns every pixel
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;  // never steal focus from whatever the user is doing
    default:
      return DefWindowProcW(h, msg, w, l);
  }
}

class Window {
 public:
  Window() = default;
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  ~Window() {
    if (hwnd_) DestroyWindow(hwnd_);
  }

  bool create(uint32_t w, uint32_t h, bool offscreen, std::string& err) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    // The class stays registered for the process lifetime so repeated runs are cheap and safe.
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
      err = "RegisterClassExW failed: " + hr_string(HRESULT_FROM_WIN32(GetLastError()));
      return false;
    }
    // Per-monitor-v2 DPI awareness for this window only (thread-scoped, restored right after), so the
    // swap chain is exactly w x h physical pixels and DWM never has to bitmap-scale it, which would
    // add a composition pass and disqualify independent flip.
    const DPI_AWARENESS_CONTEXT prev = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int x, y;
    if (offscreen) {
      x = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 64;
      y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    } else {
      x = std::max(0, (GetSystemMetrics(SM_CXSCREEN) - static_cast<int>(w)) / 2);
      y = std::max(0, (GetSystemMetrics(SM_CYSCREEN) - static_cast<int>(h)) / 2);
    }
    // Borderless popup, topmost (so other windows cannot occlude it mid-measurement), no activation and
    // no taskbar button.
    const DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | (offscreen ? 0 : WS_EX_TOPMOST);
    hwnd_ = CreateWindowExW(ex, kClassName, L"studious-palm-tree frame pacing", WS_POPUP, x, y, static_cast<int>(w),
                            static_cast<int>(h), nullptr, nullptr, inst, nullptr);
    const DWORD create_err = GetLastError();
    if (prev) SetThreadDpiAwarenessContext(prev);
    if (!hwnd_) {
      err = "CreateWindowExW failed: " + hr_string(HRESULT_FROM_WIN32(create_err));
      return false;
    }
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd_);
    pos_x_ = x;
    pos_y_ = y;
    return true;
  }

  static void pump() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }

  HWND hwnd() const { return hwnd_; }
  int x() const { return pos_x_; }
  int y() const { return pos_y_; }

 private:
  HWND hwnd_ = nullptr;
  int pos_x_ = 0, pos_y_ = 0;
};

struct StatSample {
  UINT present_count;
  UINT present_refresh_count;
  UINT sync_refresh_count;
  int64_t sync_qpc;
};

struct Renderer {
  ID3D12Device* device = nullptr;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<IDXGISwapChain3> swapchain;
  UniqueHandle waitable;  // GetFrameLatencyWaitableObject: caller must CloseHandle
  ComPtr<ID3D12DescriptorHeap> rtv_heap;
  UINT rtv_inc = 0;
  ComPtr<ID3D12Resource> buffers[kBufferCount];
  ComPtr<ID3D12CommandAllocator> allocs[kBufferCount];
  uint64_t alloc_fence[kBufferCount] = {};
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  UniqueHandle fence_event;
  uint64_t fence_value = 0;
  // True between a frame-latency wait and the Present that uses the slot it granted. A phase ends with
  // a closing wait (it timestamps the last interval) and no Present, so the slot is still held when the
  // next phase starts: waiting again there would block for the full timeout, because with
  // SetMaximumFrameLatency(1) no frame is in flight to release the waitable object.
  bool frame_slot_held = false;

  HRESULT wait_fence(uint64_t v) {
    if (fence->GetCompletedValue() >= v) return S_OK;
    HRESULT hr = fence->SetEventOnCompletion(v, fence_event.get());
    if (FAILED(hr)) return hr;
    return WaitForSingleObject(fence_event.get(), 10'000) == WAIT_OBJECT_0 ? S_OK : HRESULT_FROM_WIN32(WAIT_TIMEOUT);
  }
  HRESULT wait_idle() {
    HRESULT hr = queue->Signal(fence.Get(), ++fence_value);
    return FAILED(hr) ? hr : wait_fence(fence_value);
  }

  // Records + submits one clear of the current back buffer.
  HRESULT render(uint32_t frame, UINT& idx) {
    idx = swapchain->GetCurrentBackBufferIndex();
    if (idx >= kBufferCount) return E_UNEXPECTED;
    HRESULT hr = wait_fence(alloc_fence[idx]);
    if (FAILED(hr)) return hr;
    if (FAILED(hr = allocs[idx]->Reset())) return hr;
    if (FAILED(hr = list->Reset(allocs[idx].Get(), nullptr))) return hr;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = buffers[idx].Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    list->ResourceBarrier(1, &b);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(idx) * rtv_inc;
    // A moving colour so every presented frame differs (nothing can be elided as a duplicate).
    const float t = static_cast<float>(frame % 120) / 120.0f;
    const float color[4] = {0.10f + 0.6f * t, 0.15f, 0.70f - 0.5f * t, 1.0f};
    list->ClearRenderTargetView(rtv, color, 0, nullptr);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(1, &b);
    if (FAILED(hr = list->Close())) return hr;
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    return S_OK;
  }
};

// `vblank_synced`: the phase presents with sync interval >= 1. Only then does the SyncQPCTime delta of
// two consecutive presents equal the on-screen interval of a frame; at sync interval 0 there are many
// presents per vblank and the rare 1-present pairs whose vblank timestamp moved span arbitrary numbers
// of refreshes (observed: 14 of 600 frames, p95 = 416 ms), which would read as huge fake hitches.
json::Value display_stats_json(const std::vector<StatSample>& samples, bool vblank_synced) {
  json::Value j;
  j["samples"] = static_cast<uint64_t>(samples.size());
  std::vector<double> intervals;
  uint64_t unique = 0, presents = 0, refreshes = 0, repeated = 0;
  const StatSample* prev = nullptr;
  for (const StatSample& s : samples) {
    if (prev && s.present_count == prev->present_count) continue;  // no new frame reached the screen
    ++unique;
    // Only monotonic pairs are accounted: after DXGI_ERROR_FRAME_STATISTICS_DISJOINT the refresh counter
    // may restart, and the unsigned difference would wrap to ~4e9 "vblanks".
    if (prev && s.present_count > prev->present_count && s.present_refresh_count >= prev->present_refresh_count) {
      const UINT dp = s.present_count - prev->present_count;
      const UINT dr = s.present_refresh_count - prev->present_refresh_count;
      presents += dp;
      refreshes += dr;
      if (dr > dp) ++repeated;  // a vblank passed without a new frame from us
      if (dp == 1 && s.sync_qpc > prev->sync_qpc) intervals.push_back(vi::qpc_to_ms(s.sync_qpc - prev->sync_qpc));
    }
    prev = &s;
  }
  j["unique_present_counts"] = unique;
  j["presents_elapsed"] = presents;
  j["vblanks_elapsed"] = refreshes;
  j["gaps_with_repeated_vblank"] = repeated;
  if (vblank_synced) {
    j["display_interval_ms"] = to_json(compute_frame_time_stats(intervals));
  } else {
    j["display_interval_ms"] = nullptr;
    j["display_interval_note"] =
        "not computed at sync interval 0: SyncQPCTime is a vblank timestamp, not a per-frame flip time";
  }
  return j;
}

struct PhaseSpec {
  const char* name;
  UINT sync_interval;
  UINT present_flags;
  uint32_t frames;
};

// Runs warmup + frames presents; returns false on a fatal error (device removed etc.).
bool run_phase(Renderer& r, const PhaseSpec& spec, uint32_t warmup, json::Value& out) {
  out["name"] = spec.name;
  out["sync_interval"] = spec.sync_interval;
  out["present_flags"] = spec.present_flags;
  out["present_flags_names"] = (spec.present_flags & DXGI_PRESENT_ALLOW_TEARING) ? "DXGI_PRESENT_ALLOW_TEARING" : "";
  out["requested_frames"] = spec.frames;
  out["warmup_frames"] = warmup;

  std::vector<double> intervals, present_ms;
  intervals.reserve(spec.frames);
  present_ms.reserve(spec.frames);
  std::vector<StatSample> samples;
  samples.reserve(spec.frames);
  uint32_t occluded = 0, waitable_timeouts = 0, stats_failures = 0;
  HRESULT last_stats_hr = S_OK, fatal_hr = S_OK;
  const uint32_t total = warmup + spec.frames;
  int64_t prev = 0;
  vi::Stopwatch wall;
  // total + 1 timestamps delimit `total` intervals; the first `warmup` intervals are discarded.
  for (uint32_t f = 0; f <= total; ++f) {
    Window::pump();
    if (!r.frame_slot_held &&
        WaitForSingleObjectEx(r.waitable.get(), kWaitableTimeoutMs, TRUE) == WAIT_TIMEOUT)
      ++waitable_timeouts;
    r.frame_slot_held = true;
    const int64_t now = vi::qpc_now();
    if (f > warmup) intervals.push_back(vi::qpc_to_ms(now - prev));
    prev = now;
    if (f == total) break;

    UINT idx = 0;
    HRESULT hr = r.render(f, idx);
    if (FAILED(hr)) {
      fatal_hr = hr;
      break;
    }
    const int64_t p0 = vi::qpc_now();
    hr = r.swapchain->Present(spec.sync_interval, spec.present_flags);
    if (f >= warmup) present_ms.push_back(vi::qpc_to_ms(vi::qpc_now() - p0));
    if (SUCCEEDED(hr)) r.frame_slot_held = false;  // DXGI_STATUS_OCCLUDED is a success code too
    if (hr == DXGI_STATUS_OCCLUDED) {
      ++occluded;
    } else if (FAILED(hr)) {
      fatal_hr = hr;
      break;
    }
    if (FAILED(hr = r.queue->Signal(r.fence.Get(), ++r.fence_value))) {
      fatal_hr = hr;
      break;
    }
    r.alloc_fence[idx] = r.fence_value;
    if (f >= warmup) {
      DXGI_FRAME_STATISTICS fs{};
      const HRESULT shr = r.swapchain->GetFrameStatistics(&fs);
      if (SUCCEEDED(shr)) {
        samples.push_back({fs.PresentCount, fs.PresentRefreshCount, fs.SyncRefreshCount, fs.SyncQPCTime.QuadPart});
      } else {
        ++stats_failures;
        last_stats_hr = shr;
      }
    }
  }
  const HRESULT idle_hr = r.wait_idle();
  out["wall_seconds"] = wall.elapsed_ms() / 1000.0;
  out["measured_frames"] = static_cast<uint64_t>(intervals.size());
  out["cpu_frame_interval_ms"] = to_json(compute_frame_time_stats(intervals));
  out["present_call_ms"] = to_json(compute_frame_time_stats(present_ms));
  out["occluded_presents"] = occluded;
  out["waitable_timeouts"] = waitable_timeouts;
  UINT last_present_count = 0;
  if (SUCCEEDED(r.swapchain->GetLastPresentCount(&last_present_count))) out["last_present_count"] = last_present_count;
  json::Value ds = display_stats_json(samples, spec.sync_interval >= 1);
  ds["available"] = !samples.empty();
  ds["failures"] = stats_failures;
  if (stats_failures) ds["last_failure"] = hr_string(last_stats_hr);  // e.g. DXGI_ERROR_FRAME_STATISTICS_DISJOINT
  out["dxgi_frame_statistics"] = std::move(ds);
  if (FAILED(fatal_hr) || FAILED(idle_hr)) {
    const HRESULT bad = FAILED(fatal_hr) ? fatal_hr : idle_hr;
    out["error"] = hr_string(bad);
    if (bad == DXGI_ERROR_DEVICE_REMOVED || bad == DXGI_ERROR_DEVICE_RESET)
      out["device_removed_reason"] = hr_string(r.device->GetDeviceRemovedReason());
    return false;
  }
  return true;
}

}  // namespace

json::Value run_frame_pacing(const FramePacingConfig& cfg) {
  json::Value out;
  out["ok"] = false;
  {
    json::Value c;
    c["width"] = cfg.width;
    c["height"] = cfg.height;
    c["vsync_frames"] = cfg.vsync_frames;
    c["uncapped_frames"] = cfg.uncapped_frames;
    c["warmup_frames"] = cfg.warmup_frames;
    c["max_frame_latency"] = cfg.max_frame_latency;
    c["allow_tearing"] = cfg.allow_tearing;
    c["offscreen"] = cfg.offscreen;
    out["config"] = std::move(c);
  }
  if (cfg.width == 0 || cfg.height == 0 || cfg.width > 16384 || cfg.height > 16384) {
    out["error"] = "invalid window size";
    return out;
  }

  std::optional<D3D12Context> own;
  ID3D12Device* device = cfg.device;
  if (!device) {
    auto c = create_d3d12_context();
    if (!c) {
      out["error"] = "D3D12 device: " + c.error();
      return out;
    }
    own = std::move(*c);
    device = own->device.Get();
    out["adapter"] = own->describe();
  }

  ComPtr<IDXGIFactory5> factory;
  HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
  if (FAILED(hr)) {
    out["error"] = "CreateDXGIFactory2(IDXGIFactory5): " + hr_string(hr);
    return out;
  }
  BOOL tearing = FALSE;
  if (FAILED(factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing)))
    tearing = FALSE;
  const bool use_tearing = cfg.allow_tearing && tearing;
  out["tearing_supported"] = tearing != FALSE;

  // Declaration order matters for teardown: the window must outlive the swap chain (Renderer).
  Window window;
  std::string err;
  if (!window.create(cfg.width, cfg.height, cfg.offscreen, err)) {
    out["error"] = err;
    return out;
  }

  {
    json::Value d;
    d["window_x"] = window.x();
    d["window_y"] = window.y();
    if (HMONITOR mon = MonitorFromWindow(window.hwnd(), MONITOR_DEFAULTTONEAREST)) {
      MONITORINFOEXW mi{};
      mi.cbSize = sizeof mi;
      if (GetMonitorInfoW(mon, &mi)) {
        d["monitor"] = detail::narrow(mi.szDevice);
        DEVMODEW dm{};
        dm.dmSize = sizeof dm;
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
          d["mode_width"] = static_cast<uint64_t>(dm.dmPelsWidth);
          d["mode_height"] = static_cast<uint64_t>(dm.dmPelsHeight);
          d["refresh_hz"] = static_cast<uint64_t>(dm.dmDisplayFrequency);
        }
      }
    }
    DWM_TIMING_INFO ti{};
    ti.cbSize = sizeof ti;
    if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti))) {  // hwnd must be null on Windows 8.1+
      // Reported verbatim. On the target machine DWM reports 100 Hz / 10 ms here while the window's display
      // mode and DXGI_FRAME_STATISTICS show 60 Hz (two of the three attached displays run at 100 Hz;
      // docs/PHASE1_DESIGN.md, wave-1 notes), so treat these as advisory only.
      if (ti.rateRefresh.uiDenominator)
        d["dwm_refresh_hz"] = static_cast<double>(ti.rateRefresh.uiNumerator) / ti.rateRefresh.uiDenominator;
      if (ti.rateCompose.uiDenominator)
        d["dwm_compose_hz"] = static_cast<double>(ti.rateCompose.uiNumerator) / ti.rateCompose.uiDenominator;
      d["dwm_refresh_period_ms"] = vi::qpc_to_ms(static_cast<int64_t>(ti.qpcRefreshPeriod));
    }
    d["window_dpi"] = static_cast<uint64_t>(GetDpiForWindow(window.hwnd()));
    // 2 == DPI_AWARENESS_PER_MONITOR_AWARE: window_dpi is then the monitor's real DPI (96 == 100% scale).
    d["window_dpi_awareness"] =
        static_cast<int>(GetAwarenessFromDpiAwarenessContext(GetWindowDpiAwarenessContext(window.hwnd())));
    out["display"] = std::move(d);
  }

  Renderer r;
  r.device = device;
  D3D12_COMMAND_QUEUE_DESC qd{};
  qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  if (FAILED(hr = device->CreateCommandQueue(&qd, IID_PPV_ARGS(&r.queue)))) {
    out["error"] = "CreateCommandQueue: " + hr_string(hr);
    return out;
  }

  DXGI_SWAP_CHAIN_DESC1 sd{};
  sd.Width = cfg.width;
  sd.Height = cfg.height;
  sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sd.Stereo = FALSE;
  sd.SampleDesc = {1, 0};
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.BufferCount = kBufferCount;
  sd.Scaling = DXGI_SCALING_STRETCH;
  sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (use_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
  ComPtr<IDXGISwapChain1> sc1;
  hr = factory->CreateSwapChainForHwnd(r.queue.Get(), window.hwnd(), &sd, nullptr, nullptr, &sc1);
  if (FAILED(hr)) {
    out["error"] = "CreateSwapChainForHwnd: " + hr_string(hr);
    return out;
  }
  factory->MakeWindowAssociation(window.hwnd(), DXGI_MWA_NO_ALT_ENTER);
  if (FAILED(hr = sc1.As(&r.swapchain))) {
    out["error"] = "IDXGISwapChain3: " + hr_string(hr);
    return out;
  }
  const UINT latency = std::clamp<UINT>(cfg.max_frame_latency, 1, 16);
  if (FAILED(hr = r.swapchain->SetMaximumFrameLatency(latency))) {
    out["error"] = "SetMaximumFrameLatency: " + hr_string(hr);
    return out;
  }
  r.waitable.reset(r.swapchain->GetFrameLatencyWaitableObject());
  if (!r.waitable.valid()) {
    out["error"] = "GetFrameLatencyWaitableObject returned null";
    return out;
  }
  {
    json::Value s;
    s["swap_effect"] = "DXGI_SWAP_EFFECT_FLIP_DISCARD";
    s["buffer_count"] = kBufferCount;
    s["format"] = "DXGI_FORMAT_B8G8R8A8_UNORM";
    s["frame_latency_waitable"] = true;
    s["allow_tearing_flag"] = use_tearing;
    s["max_frame_latency"] = latency;
    out["swapchain"] = std::move(s);
  }

  D3D12_DESCRIPTOR_HEAP_DESC hd{};
  hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  hd.NumDescriptors = kBufferCount;
  if (FAILED(hr = device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&r.rtv_heap)))) {
    out["error"] = "CreateDescriptorHeap: " + hr_string(hr);
    return out;
  }
  r.rtv_inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  for (UINT i = 0; i < kBufferCount; ++i) {
    if (FAILED(hr = r.swapchain->GetBuffer(i, IID_PPV_ARGS(&r.buffers[i]))) ||
        FAILED(hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&r.allocs[i])))) {
      out["error"] = "back buffer / allocator setup: " + hr_string(hr);
      return out;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE h = r.rtv_heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<SIZE_T>(i) * r.rtv_inc;
    device->CreateRenderTargetView(r.buffers[i].Get(), nullptr, h);
  }
  if (FAILED(hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, r.allocs[0].Get(), nullptr,
                                            IID_PPV_ARGS(&r.list))) ||
      FAILED(hr = r.list->Close()) || FAILED(hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&r.fence)))) {
    out["error"] = "command list / fence setup: " + hr_string(hr);
    return out;
  }
  r.fence_event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  if (!r.fence_event.valid()) {
    out["error"] = "CreateEventW failed";
    return out;
  }

  json::Value phases = json::Value::array();
  bool ok = true;
  const PhaseSpec specs[] = {
      {"vsync", 1, 0, cfg.vsync_frames},
      {use_tearing ? "uncapped_tearing" : "uncapped", 0, use_tearing ? static_cast<UINT>(DXGI_PRESENT_ALLOW_TEARING) : 0u,
       cfg.uncapped_frames},
  };
  for (const PhaseSpec& spec : specs) {
    if (spec.frames == 0) continue;
    json::Value pj;
    ok = run_phase(r, spec, cfg.warmup_frames, pj) && ok;
    const json::Value* st = pj.find("cpu_frame_interval_ms");
    VI_INFO("gpu_ext: frame pacing phase '%s' done (%s)", spec.name, st ? "measured" : "no data");
    phases.push(std::move(pj));
    if (!ok) break;
  }
  out["phases"] = std::move(phases);
  out["ok"] = ok;
  // Teardown order: Renderer (swap chain, waitable handle) before Window (declared earlier).
  return out;
}

}  // namespace vi::gpu_ext
