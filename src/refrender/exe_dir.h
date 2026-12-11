#pragma once
// Directory of the running executable: vi_copy_runtime_dlls deploys refrender's run-time DLLs there (DXC, XeSS,
// DirectStorage), and the features load them from it. Shared by the core and the feature files.
#include <windows.h>

#include <filesystem>
#include <string>

namespace vi::refrender::detail {

// Empty when GetModuleFileNameW fails. The buffer grows until a long path fits.
inline std::filesystem::path exe_dir() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) {
      buf.resize(n);
      return std::filesystem::path(buf).parent_path();
    }
    buf.resize(buf.size() * 2);
  }
}

}  // namespace vi::refrender::detail
