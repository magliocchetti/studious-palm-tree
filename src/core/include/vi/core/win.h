#pragma once
// Shared Win32 helpers for every component: RAII handle/module owners, Win32 error text and UTF-8 <-> UTF-16
// conversion. (to_utf8 / to_wide moved here from vi::gpu in Phase 1 wave 0; vi/gpu/d3d12_common.h re-exports
// them.) This header deliberately includes <windows.h>: it is the Windows boundary of vi_core.
#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace vi {

// RAII Win32 HANDLE (CloseHandle). nullptr and INVALID_HANDLE_VALUE both mean "empty", because CreateFileW
// reports failure with INVALID_HANDLE_VALUE while most other creators return nullptr.
class UniqueHandle {
 public:
  UniqueHandle() = default;
  explicit UniqueHandle(HANDLE h) : h_(h) {}
  ~UniqueHandle() { reset(); }
  UniqueHandle(const UniqueHandle&) = delete;
  UniqueHandle& operator=(const UniqueHandle&) = delete;
  UniqueHandle(UniqueHandle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
  UniqueHandle& operator=(UniqueHandle&& o) noexcept {
    if (this != &o) reset(std::exchange(o.h_, nullptr));
    return *this;
  }
  void reset(HANDLE h = nullptr) {
    if (valid()) CloseHandle(h_);
    h_ = h;
  }
  [[nodiscard]] HANDLE release() { return std::exchange(h_, nullptr); }
  HANDLE get() const { return h_; }
  bool valid() const { return h_ != nullptr && h_ != INVALID_HANDLE_VALUE; }
  explicit operator bool() const { return valid(); }

 private:
  HANDLE h_ = nullptr;
};

// RAII HMODULE from LoadLibrary*W (FreeLibrary).
class UniqueModule {
 public:
  UniqueModule() = default;
  explicit UniqueModule(HMODULE m) : m_(m) {}
  ~UniqueModule() { reset(); }
  UniqueModule(const UniqueModule&) = delete;
  UniqueModule& operator=(const UniqueModule&) = delete;
  UniqueModule(UniqueModule&& o) noexcept : m_(std::exchange(o.m_, nullptr)) {}
  UniqueModule& operator=(UniqueModule&& o) noexcept {
    if (this != &o) reset(std::exchange(o.m_, nullptr));
    return *this;
  }
  void reset(HMODULE m = nullptr) {
    if (m_) FreeLibrary(m_);
    m_ = m;
  }
  [[nodiscard]] HMODULE release() { return std::exchange(m_, nullptr); }
  HMODULE get() const { return m_; }
  bool valid() const { return m_ != nullptr; }
  explicit operator bool() const { return valid(); }

 private:
  HMODULE m_ = nullptr;
};

// "win32 error <code>: <system message>" (FormatMessageW, trailing CR/LF and '.' trimmed). Unknown codes
// give "win32 error <code>".
std::string win32_error_string(DWORD code);

// UTF-16 -> UTF-8 and back (CP_UTF8). Invalid input sequences are replaced with U+FFFD by the OS; an empty
// string is returned only for empty input or an API failure.
std::string to_utf8(std::wstring_view w);
std::wstring to_wide(std::string_view s);

}  // namespace vi
