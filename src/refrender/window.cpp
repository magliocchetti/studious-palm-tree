#include "window.h"

#include <algorithm>

namespace vi::refrender::detail {

namespace {

constexpr wchar_t kClassName[] = L"VI_REFRENDER_Window";

// Restores the thread's DPI awareness context on scope exit.
class ScopedDpiContext {
 public:
  explicit ScopedDpiContext(DPI_AWARENESS_CONTEXT ctx) : prev_(SetThreadDpiAwarenessContext(ctx)) {}
  ~ScopedDpiContext() {
    if (prev_) SetThreadDpiAwarenessContext(prev_);
  }
  ScopedDpiContext(const ScopedDpiContext&) = delete;
  ScopedDpiContext& operator=(const ScopedDpiContext&) = delete;

 private:
  DPI_AWARENESS_CONTEXT prev_;
};

}  // namespace

LRESULT CALLBACK Window::wnd_proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
  if (msg == WM_NCCREATE) {
    const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(l);
    SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
  }
  auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(h, GWLP_USERDATA));
  switch (msg) {
    case WM_ERASEBKGND:
      return 1;  // the swap chain owns every pixel
    case WM_MOUSEACTIVATE:
      if (self && !self->activate_) return MA_NOACTIVATE;  // tests never steal focus
      break;
    case WM_CLOSE:
      if (self) self->closed_ = true;
      return 0;  // destroyed by ~Window, after the swap chain is gone
    case WM_KEYDOWN:
      if (w == VK_ESCAPE && self) self->closed_ = true;
      return 0;
    default:
      break;
  }
  return DefWindowProcW(h, msg, w, l);
}

Window::~Window() {
  if (hwnd_) {
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
    DestroyWindow(hwnd_);
    pump();
  }
}

bool Window::create(const WindowOptions& o, std::string& err) {
  borderless_ = o.borderless;
  activate_ = o.activate;
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof wc;
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &Window::wnd_proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kClassName;
  // The class stays registered for the process lifetime (repeated runs in one test process).
  if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    err = "RegisterClassExW failed: " + vi::win32_error_string(GetLastError());
    return false;
  }

  ScopedDpiContext dpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  const POINT origin{0, 0};
  HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO mi{};
  mi.cbSize = sizeof mi;
  if (!mon || !GetMonitorInfoW(mon, &mi)) {
    err = "GetMonitorInfoW failed (no interactive desktop?)";
    return false;
  }
  const RECT& mr = mi.rcMonitor;
  const RECT& wa = mi.rcWork;
  const DWORD ex = activate_ ? 0 : (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
  DWORD style = 0;
  int x = 0, y = 0, w = 0, h = 0;
  if (borderless_) {
    style = WS_POPUP;
    w = o.width ? static_cast<int>(o.width) : mr.right - mr.left;
    h = o.height ? static_cast<int>(o.height) : mr.bottom - mr.top;
    x = mr.left;
    y = mr.top;
  } else {
    style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    w = o.width ? static_cast<int>(o.width) : 0;
    h = o.height ? static_cast<int>(o.height) : 0;
    // Provisional size; corrected below once the window's own DPI is known.
    x = wa.left + 32;
    y = wa.top + 32;
  }
  hwnd_ = CreateWindowExW(ex, kClassName, L"studious-palm-tree refrender", style, x, y, std::max(w, 64),
                          std::max(h, 64), nullptr, nullptr, inst, this);
  if (!hwnd_) {
    err = "CreateWindowExW failed: " + vi::win32_error_string(GetLastError());
    return false;
  }
  if (!borderless_) {
    const UINT wdpi = GetDpiForWindow(hwnd_);
    RECT frame{0, 0, 0, 0};
    AdjustWindowRectExForDpi(&frame, style, FALSE, ex, wdpi);
    const int fw = frame.right - frame.left, fh = frame.bottom - frame.top;
    const int max_cw = std::max<int>(64, (wa.right - wa.left) - fw);
    const int max_ch = std::max<int>(64, (wa.bottom - wa.top) - fh);
    const int cw = w ? w : max_cw;
    const int ch = h ? h : max_ch;
    const int ww = cw + fw, wh = ch + fh;
    x = wa.left + std::max<int>(0, ((wa.right - wa.left) - ww) / 2);
    y = wa.top + std::max<int>(0, ((wa.bottom - wa.top) - wh) / 2);
    SetWindowPos(hwnd_, nullptr, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
  }
  ShowWindow(hwnd_, activate_ ? SW_SHOW : SW_SHOWNOACTIVATE);
  if (activate_) SetForegroundWindow(hwnd_);
  UpdateWindow(hwnd_);
  RECT cr{};
  GetClientRect(hwnd_, &cr);
  client_w_ = static_cast<uint32_t>(std::max<LONG>(1, cr.right - cr.left));
  client_h_ = static_cast<uint32_t>(std::max<LONG>(1, cr.bottom - cr.top));
  x_ = x;
  y_ = y;
  pump();
  return true;
}

bool Window::pump() {
  MSG msg;
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return !closed_;
}

vi::json::Value Window::describe() const {
  vi::json::Value d = vi::json::Value::object();
  d["x"] = x_;
  d["y"] = y_;
  d["client_width"] = client_w_;
  d["client_height"] = client_h_;
  d["borderless"] = borderless_;
  d["activated"] = activate_;
  if (!hwnd_) return d;
  d["dpi"] = static_cast<uint64_t>(GetDpiForWindow(hwnd_));
  if (HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST)) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(mon, &mi)) {
      d["monitor"] = vi::to_utf8(mi.szDevice);
      d["monitor_primary"] = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
      DEVMODEW dm{};
      dm.dmSize = sizeof dm;
      if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) {
        d["mode_width"] = static_cast<uint64_t>(dm.dmPelsWidth);
        d["mode_height"] = static_cast<uint64_t>(dm.dmPelsHeight);
        d["mode_refresh_hz"] = static_cast<uint64_t>(dm.dmDisplayFrequency);
      }
    }
  }
  return d;
}

}  // namespace vi::refrender::detail
