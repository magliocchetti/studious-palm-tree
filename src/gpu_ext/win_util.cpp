#include "win_util.h"

#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "vi/core/log.h"

namespace vi::gpu_ext::detail {

std::string narrow(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
  return out;
}

std::string hr_string(HRESULT hr) { return vi::log::hresult_string(hr); }

std::string hr_hex(HRESULT hr) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "0x%08lX", static_cast<unsigned long>(hr));
  return buf;
}

std::filesystem::path exe_dir() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) {
      buf.resize(n);
      break;
    }
    buf.resize(buf.size() * 2);  // truncated: grow and retry (long-path aware)
  }
  return std::filesystem::path(buf).parent_path();
}

static std::string ver4(const uint16_t v[4]) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%u.%u.%u.%u", v[0], v[1], v[2], v[3]);
  return buf;
}
std::string FileVersion::file_string() const { return ver4(file); }
std::string FileVersion::product_string() const { return ver4(product); }

FileVersion file_version(const std::filesystem::path& p) {
  FileVersion fv;
  DWORD ignored = 0;
  const DWORD size = GetFileVersionInfoSizeW(p.c_str(), &ignored);
  if (size == 0) return fv;
  std::vector<std::byte> block(size);
  if (!GetFileVersionInfoW(p.c_str(), 0, size, block.data())) return fv;
  VS_FIXEDFILEINFO* ffi = nullptr;
  UINT len = 0;
  if (!VerQueryValueW(block.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) || !ffi ||
      len < sizeof(VS_FIXEDFILEINFO) || ffi->dwSignature != 0xFEEF04BDu)
    return fv;
  fv.file[0] = HIWORD(ffi->dwFileVersionMS);
  fv.file[1] = LOWORD(ffi->dwFileVersionMS);
  fv.file[2] = HIWORD(ffi->dwFileVersionLS);
  fv.file[3] = LOWORD(ffi->dwFileVersionLS);
  fv.product[0] = HIWORD(ffi->dwProductVersionMS);
  fv.product[1] = LOWORD(ffi->dwProductVersionMS);
  fv.product[2] = HIWORD(ffi->dwProductVersionLS);
  fv.product[3] = LOWORD(ffi->dwProductVersionLS);
  fv.ok = true;
  return fv;
}

json::Value file_info_json(const std::filesystem::path& p) {
  json::Value v;
  std::error_code ec;
  const bool present = std::filesystem::is_regular_file(p, ec);
  v["present"] = present;
  v["path"] = narrow(p.native());
  if (!present) return v;
  const auto size = std::filesystem::file_size(p, ec);
  if (!ec) v["size_bytes"] = static_cast<uint64_t>(size);
  const FileVersion fv = file_version(p);
  if (fv.ok) {
    v["file_version"] = fv.file_string();
    v["product_version"] = fv.product_string();
  } else {
    v["file_version"] = nullptr;
  }
  return v;
}

const LoadedModule& load_pinned_module(const wchar_t* name) {
  static std::mutex mu;
  static std::map<std::wstring, std::unique_ptr<LoadedModule>> cache;  // never erased: see header
  std::lock_guard lock(mu);
  auto& slot = cache[name];
  if (slot) return *slot;
  slot = std::make_unique<LoadedModule>();
  // Bare name + SEARCH_APPLICATION_DIR|SEARCH_DEFAULT_DIRS: the exe directory (where the SDK DLLs are
  // deployed) is searched first, then System32 / AddDllDirectory dirs; never the current directory or
  // PATH. The same flags govern resolution of the module's own static dependencies.
  HMODULE h = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (!h) {
    slot->error = GetLastError();
    VI_INFO("gpu_ext: LoadLibraryExW(%s) failed: %s", narrow(name).c_str(),
            hr_string(HRESULT_FROM_WIN32(slot->error)).c_str());
    return *slot;
  }
  slot->handle = h;
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(h, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) {
      buf.clear();
      break;
    }
    if (n < buf.size()) {
      buf.resize(n);
      break;
    }
    buf.resize(buf.size() * 2);
  }
  slot->path = buf;
  return *slot;
}

}  // namespace vi::gpu_ext::detail
