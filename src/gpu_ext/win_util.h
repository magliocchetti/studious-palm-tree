#pragma once
// Internal Win32 helpers for vi_gpu_ext (not installed / not part of the public API).
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

#include "vi/core/json.h"

namespace vi::gpu_ext::detail {

std::string narrow(std::wstring_view w);
std::string hr_string(HRESULT hr);  // "0x887A0005 <system message>"
std::string hr_hex(HRESULT hr);     // "0x887A0005"

// Directory containing the running executable (where vi_copy_runtime_dlls deploys vendor DLLs).
std::filesystem::path exe_dir();

struct FileVersion {
  bool ok = false;
  uint16_t file[4] = {};     // VS_FIXEDFILEINFO dwFileVersionMS/LS split into 4 x 16 bit
  uint16_t product[4] = {};  // VS_FIXEDFILEINFO dwProductVersionMS/LS
  std::string file_string() const;
  std::string product_string() const;
};
FileVersion file_version(const std::filesystem::path& p);

// {"present", "path", "size_bytes", "file_version", "product_version"} for a file on disk.
json::Value file_info_json(const std::filesystem::path& p);

// RAII Win32 HANDLE (CloseHandle). INVALID_HANDLE_VALUE and nullptr are both "empty".
class UniqueHandle {
 public:
  UniqueHandle() = default;
  explicit UniqueHandle(HANDLE h) : h_(h) {}
  ~UniqueHandle() { reset(); }
  UniqueHandle(const UniqueHandle&) = delete;
  UniqueHandle& operator=(const UniqueHandle&) = delete;
  UniqueHandle(UniqueHandle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
  UniqueHandle& operator=(UniqueHandle&& o) noexcept {
    if (this != &o) {
      reset();
      h_ = std::exchange(o.h_, nullptr);
    }
    return *this;
  }
  void reset(HANDLE h = nullptr) {
    if (valid()) CloseHandle(h_);
    h_ = h;
  }
  HANDLE get() const { return h_; }
  bool valid() const { return h_ != nullptr && h_ != INVALID_HANDLE_VALUE; }

 private:
  HANDLE h_ = nullptr;
};

// A vendor runtime DLL loaded from the application directory and pinned for the process lifetime.
//
// Why never FreeLibrary: libxess/libxell export INTC_D3D12_RegisterDriverCallbacks and GPU-crash-dump
// hooks, i.e. the Intel driver may call back into them for as long as the D3D12 device lives, and
// XeSS / DirectStorage run internal worker threads. Unloading them while any of that is alive is a
// use-after-unload. Loading is cached, so repeated probes do not accumulate references.
struct LoadedModule {
  HMODULE handle = nullptr;
  DWORD error = 0;                  // GetLastError() of the failed LoadLibraryExW
  std::filesystem::path path;       // resolved path of the loaded module
  bool loaded() const { return handle != nullptr; }
  template <class Fn>
  Fn proc(const char* name) const {
    // FARPROC -> typed function pointer: the only way GetProcAddress results can be used.
    return handle ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(handle, name))) : nullptr;
  }
};

// LoadLibraryExW(name, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS).
// `name` must be a bare file name (no directories) so the current directory is never searched.
const LoadedModule& load_pinned_module(const wchar_t* name);

}  // namespace vi::gpu_ext::detail
