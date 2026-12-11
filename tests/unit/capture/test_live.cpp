// test_capture_live (LABELS privileged, MUST-RUN after OA-4): a real-time capture of a 120-frame flip-model swap
// chain presented by THIS process yields at least 100 records and valid health, and once records start, every
// Present call up to the second-to-last has one: only the final present may lack a record (it is the swap chain's
// last displayed present, which PresentMon's metrics never emit; capture.h stop()). Before the end-of-trace release
// the last ~0.5 s of presents stayed deferred inside PresentData and this failed (records=92 of 120). Exits 77
// (skip) while the token may not start real-time ETW sessions (neither elevated nor in Performance Log Users). The
// only ETW session involved is the one this test starts; EtwPresentCapture stops it on every path (stop() /
// destructor).
#include <windows.h>
// D3D11 / DXGI after windows.h.
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "vi/capture/capture.h"
#include "vi/core/test.h"
#include "vi/core/timer.h"

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kClass[] = L"vi_capture_live_test";

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) { return DefWindowProcW(hwnd, msg, wp, lp); }

struct Window {
  HWND hwnd = nullptr;
  Window() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    hwnd = CreateWindowExW(WS_EX_NOACTIVATE, kClass, L"vi_capture live test", WS_POPUP | WS_VISIBLE, 0, 0, 256, 256,
                           nullptr, nullptr, wc.hInstance, nullptr);
  }
  ~Window() {
    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassW(kClass, GetModuleHandleW(nullptr));
  }
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
};

void pump_messages() {
  MSG msg;
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

}  // namespace

VI_TEST(live_capture_of_own_flip_model_swap_chain) {
  const auto privilege = vi::capture::probe_capture_privilege();
  if (privilege.level == vi::capture::CapturePrivilege::None) {
    VI_SKIP("real-time ETW not permitted (OA-4): " + privilege.owner_action);
  }
  if (!vi::capture::presentmon_available()) VI_SKIP("built without the PresentMon subset");

  Window window;
  VI_REQUIRE(window.hwnd != nullptr);
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                                 0, D3D11_SDK_VERSION, &device, nullptr, &context);
  if (FAILED(hr)) VI_SKIP("no hardware D3D11 device");
  ComPtr<IDXGIFactory2> factory;
  VI_REQUIRE(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
  DXGI_SWAP_CHAIN_DESC1 desc{};
  desc.Width = 256;
  desc.Height = 256;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.BufferCount = 2;
  desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  ComPtr<IDXGISwapChain1> swap_chain;
  VI_REQUIRE(SUCCEEDED(factory->CreateSwapChainForHwnd(device.Get(), window.hwnd, &desc, nullptr, nullptr, &swap_chain)));

  vi::capture::EtwPresentCapture capture;
  vi::capture::CaptureConfig cfg;
  cfg.target_pids = {GetCurrentProcessId()};
  cfg.stop_stale_on_conflict = false;  // never stop a session this test did not create
  const auto started = capture.start(cfg);
  if (!started) {
    ::vi::test::report_failure(__FILE__, __LINE__, "start: " + started.error().message);
    throw ::vi::test::Failure{};
  }
  // Let the consumer thread enter ProcessTrace before the frames that are counted.
  Sleep(500);

  std::vector<std::pair<int64_t, int64_t>> calls;  // [begin, end] QPC of each Present call
  for (int frame = 0; frame < 120; ++frame) {
    ComPtr<ID3D11Texture2D> back;
    VI_REQUIRE(SUCCEEDED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back))));
    ComPtr<ID3D11RenderTargetView> rtv;
    VI_REQUIRE(SUCCEEDED(device->CreateRenderTargetView(back.Get(), nullptr, &rtv)));
    const float shade = static_cast<float>(frame % 2);
    const float color[4] = {shade, 0.25f, 1.0f - shade, 1.0f};
    context->ClearRenderTargetView(rtv.Get(), color);
    const int64_t begin = vi::qpc_now();
    VI_REQUIRE(SUCCEEDED(swap_chain->Present(1, 0)));
    calls.emplace_back(begin, vi::qpc_now());
    pump_messages();
  }
  const int64_t last_present = vi::qpc_now();
  capture.stop(last_present);

  std::vector<vi::capture::FrameRecord> records;
  capture.poll(records);
  size_t own = 0;
  std::vector<int> rows(calls.size(), 0);
  for (const auto& r : records) {
    if (r.process_id != GetCurrentProcessId()) continue;
    ++own;
    for (size_t i = 0; i < calls.size(); ++i) {
      const auto start = static_cast<int64_t>(r.present_start_qpc);
      if (start >= calls[i].first && start <= calls[i].second) ++rows[i];
    }
  }
  std::string without_row;
  for (size_t i = 0; i < rows.size(); ++i)
    if (rows[i] == 0) without_row += (without_row.empty() ? "" : ",") + std::to_string(i);
  const auto health = capture.health();
  std::printf("    records=%zu own=%zu events_lost=%llu buffers_lost=%llu overflowed=%llu released_at_end=%llu "
              "incomplete_at_end=%llu\n    Present calls without a record: %s\n",
              records.size(), own, static_cast<unsigned long long>(health.events_lost),
              static_cast<unsigned long long>(health.buffers_lost),
              static_cast<unsigned long long>(health.overflowed_presents),
              static_cast<unsigned long long>(health.released_at_end),
              static_cast<unsigned long long>(health.incomplete_at_end), without_row.empty() ? "none" : without_row.c_str());
  VI_CHECK(own >= 100);
  VI_CHECK(health.valid());
  // The tail rule: after the first recorded present, none but the final one is missing.
  size_t first = 0;
  while (first < rows.size() && rows[first] == 0) ++first;
  size_t gaps = 0;
  for (size_t i = first; i + 1 < rows.size(); ++i) gaps += rows[i] == 0;
  VI_CHECK_EQ(gaps, size_t{0});
}
