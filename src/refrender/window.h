#pragma once
// Win32 window for windowed refrender runs (needs the interactive desktop).
//   borderless: WS_POPUP at the primary monitor's origin; width/height 0 = the monitor's resolution, so a
//               full-size window is eligible for independent flip.
//   windowed:   non-resizable overlapped window, client area width x height (0 = the largest client area that fits
//               the primary monitor's work area), centred on that work area.
// Per-monitor-v2 DPI awareness is set for this thread while the window is created, so the client size is in
// physical pixels and DWM never bitmap-scales the swap chain.
// Tests show the window without activation (WS_EX_NOACTIVATE, SW_SHOWNOACTIVATE, no taskbar button); benchmark
// runs activate it.
#include <cstdint>
#include <string>

#include "vi/core/json.h"
#include "vi/core/win.h"

namespace vi::refrender::detail {

struct WindowOptions {
  uint32_t width = 0, height = 0;  // client size; 0 = see header comment
  bool borderless = true;
  bool activate = false;
};

class Window {
 public:
  Window() = default;
  ~Window();
  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;

  // Returns false with `err` set when no window can be created (e.g. no interactive desktop).
  bool create(const WindowOptions& o, std::string& err);
  // Dispatches pending messages. Returns false once the window was closed (WM_CLOSE, Esc in an active window).
  bool pump();

  HWND hwnd() const { return hwnd_; }
  uint32_t client_width() const { return client_w_; }
  uint32_t client_height() const { return client_h_; }
  bool closed() const { return closed_; }
  // {x, y, client_width, client_height, borderless, activated, dpi, monitor, monitor_primary, mode_width,
  //  mode_height, mode_refresh_hz}. The refresh rate is the display MODE's (EnumDisplaySettingsW), never DWM timing.
  vi::json::Value describe() const;

 private:
  static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM w, LPARAM l);

  HWND hwnd_ = nullptr;
  uint32_t client_w_ = 0, client_h_ = 0;
  int x_ = 0, y_ = 0;
  bool borderless_ = true;
  bool activate_ = false;
  bool closed_ = false;
};

}  // namespace vi::refrender::detail
