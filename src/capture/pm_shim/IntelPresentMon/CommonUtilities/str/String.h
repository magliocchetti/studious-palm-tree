#pragma once
// studious-palm-tree shim for PresentMon's IntelPresentMon/CommonUtilities/str/String.h (original code,
// written for this project). Overlaid into <build>/pm_subset by src/capture/cmake/ViPresentData.cmake.
//
// The vendored subset only calls ToNarrow() (PresentMonTraceConsumer.cpp, logging a TraceLogging event name).
// Header-only and free of <windows.h>: UTF-16 -> UTF-8 is encoded here (RFC 3629); an unpaired surrogate is
// replaced with U+FFFD, matching what WideCharToMultiByte(CP_UTF8) does for invalid input.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pmon::util::str {

inline std::string ToNarrow(std::wstring_view wide) noexcept {
  static_assert(sizeof(wchar_t) == 2, "Windows wchar_t is UTF-16");
  std::string out;
  try {
    out.reserve(wide.size());
    for (size_t i = 0; i < wide.size(); ++i) {
      uint32_t cp = static_cast<uint16_t>(wide[i]);
      if (cp >= 0xD800 && cp <= 0xDBFF) {
        const uint32_t lo = i + 1 < wide.size() ? static_cast<uint16_t>(wide[i + 1]) : 0u;
        if (lo >= 0xDC00 && lo <= 0xDFFF) {
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          ++i;
        } else {
          cp = 0xFFFD;
        }
      } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
        cp = 0xFFFD;
      }
      if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
      } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      }
    }
  } catch (...) {
    out.clear();
  }
  return out;
}

inline std::string ToNarrow(const std::wstring& wide) noexcept { return ToNarrow(std::wstring_view(wide)); }
inline std::string ToNarrow(const wchar_t* wide) noexcept {
  return wide ? ToNarrow(std::wstring_view(wide)) : std::string{};
}

}  // namespace pmon::util::str
