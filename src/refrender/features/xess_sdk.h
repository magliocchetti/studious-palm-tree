#pragma once
// Run-time binding to the Intel XeSS 3 SDK DLLs (libxess.dll, libxell.dll, libxess_fg.dll) for the xess_sr, xell and
// xefg features. No import library is linked: each DLL is loaded from the executable's directory, where
// vi_copy_runtime_dlls deploys the pinned SDK copy (third_party/xess/bin), and every export is resolved by the exact
// name its SDK header declares, with that declaration's type (decltype(&xessD3D12Init) ...).
#include <windows.h>

#include <string>

#include "vi/refrender/feature.h"

namespace vi::refrender::xess_sdk {

// FeatureTraits::probe: `dll` exists next to the executable. Deliberately a file check, not a load: a schema dump runs
// no vendor DllMain. A DLL that is present but does not load or lacks an export fails in Library (exit 5 too).
FeatureAvailability dll_next_to_exe(const wchar_t* dll);

class Library {
 public:
  // LoadLibraryExW(dll, APPLICATION_DIR | DEFAULT_DIRS): never the current directory or PATH. The module is never
  // freed: libxess/libxell register driver callbacks (INTC_D3D12_RegisterDriverCallbacks) and run worker threads
  // for as long as the device lives, so unloading would be a use-after-unload (same policy as vi_gpu_ext).
  // Throws FeatureUnavailableError.
  explicit Library(const wchar_t* dll);

  // The export `name`, typed as Fn (e.g. decltype(&xellSleep)). Throws FeatureUnavailableError when it is missing.
  template <class Fn>
  Fn get(const char* name) const {
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(proc(name)));
  }

 private:
  FARPROC proc(const char* name) const;
  HMODULE module_ = nullptr;
  std::string dll_;
};

// The three SDKs share one result convention: 0 success, > 0 warning, < 0 error (xess.h xess_result_t,
// xell.h xell_result_t, xefg_swapchain.h xefg_swapchain_result_t). Throws std::runtime_error on an error.
[[noreturn]] void fail(const char* call, int result);
template <class R>
R check(R result, const char* call) {
  if (static_cast<int>(result) < 0) fail(call, static_cast<int>(result));
  return result;
}

// For context creation: -1 (UNSUPPORTED_DEVICE) and -2 (UNSUPPORTED_DRIVER), the same codes in all three headers, mean
// the feature is unavailable on this GPU/driver (FeatureUnavailableError, exit 5); other errors throw as check().
[[noreturn]] void unsupported(const char* call, int result);
template <class R>
void check_create(R result, const char* call) {
  if (const int r = static_cast<int>(result); r == -1 || r == -2) unsupported(call, r);
  check(result, call);
}

// "major.minor.patch" of the SDKs' identical version structs.
template <class V>
std::string version_string(const V& v) {
  return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

}  // namespace vi::refrender::xess_sdk
