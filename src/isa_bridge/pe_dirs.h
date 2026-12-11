#pragma once
// PE32+ header fields the bridge needs beyond vi::recomp::Image (data directories, the ImageBase field offset).
// The image was already validated by parse_pe64; every read is still bounds-checked against the file bytes.
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace vi::isa_bridge::detail {

struct PeLayout {
  uint64_t optional_header = 0;  // file offset of IMAGE_OPTIONAL_HEADER64
  IMAGE_OPTIONAL_HEADER64 oh{};
  uint32_t directories = 0;      // usable DataDirectory entries
};

inline std::optional<PeLayout> pe_layout(std::span<const uint8_t> file) {
  auto read = [&](uint64_t off, void* dst, size_t n) {
    if (off > file.size() || n > file.size() - off) return false;
    std::memcpy(dst, file.data() + off, n);
    return true;
  };
  IMAGE_DOS_HEADER dos{};
  if (!read(0, &dos, sizeof dos) || dos.e_lfanew < 0) return std::nullopt;
  IMAGE_FILE_HEADER fh{};
  const uint64_t nt = static_cast<uint64_t>(dos.e_lfanew);
  if (!read(nt + 4, &fh, sizeof fh)) return std::nullopt;
  PeLayout l;
  l.optional_header = nt + 4 + sizeof(IMAGE_FILE_HEADER);
  const size_t n = std::min<size_t>(fh.SizeOfOptionalHeader, sizeof l.oh);
  if (n < offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) || !read(l.optional_header, &l.oh, n)) return std::nullopt;
  const size_t fit = (n - offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory)) / sizeof(IMAGE_DATA_DIRECTORY);
  l.directories = static_cast<uint32_t>(std::min<size_t>({l.oh.NumberOfRvaAndSizes, IMAGE_NUMBEROF_DIRECTORY_ENTRIES, fit}));
  return l;
}

inline IMAGE_DATA_DIRECTORY directory(const PeLayout& l, unsigned index) {
  return index < l.directories ? l.oh.DataDirectory[index] : IMAGE_DATA_DIRECTORY{};
}

}  // namespace vi::isa_bridge::detail
