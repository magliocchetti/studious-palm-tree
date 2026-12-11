#include "xess_sdk.h"

#include <filesystem>
#include <stdexcept>
#include <system_error>

#include "exe_dir.h"
#include "vi/core/win.h"

namespace vi::refrender::xess_sdk {

FeatureAvailability dll_next_to_exe(const wchar_t* dll) {
  std::error_code ec;
  if (std::filesystem::is_regular_file(detail::exe_dir() / dll, ec)) return {};
  return {false, vi::to_utf8(dll) + " not found next to the executable"};
}

Library::Library(const wchar_t* dll) : dll_(vi::to_utf8(dll)) {
  module_ = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (!module_)
    throw FeatureUnavailableError("cannot load " + dll_ + ": " + vi::win32_error_string(GetLastError()));
}

FARPROC Library::proc(const char* name) const {
  const FARPROC p = GetProcAddress(module_, name);
  if (!p) throw FeatureUnavailableError(dll_ + " does not export " + name);
  return p;
}

void fail(const char* call, int result) {
  throw std::runtime_error(std::string(call) + " failed with result " + std::to_string(result));
}

void unsupported(const char* call, int result) {
  throw FeatureUnavailableError(std::string(call) + ": the GPU or driver is not supported (result " +
                                std::to_string(result) + ")");
}

}  // namespace vi::refrender::xess_sdk
