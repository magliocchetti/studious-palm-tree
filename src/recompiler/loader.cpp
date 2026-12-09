#include <cstdio>
#include <fstream>

#include "vi/recomp/image.h"

namespace vi::recomp {

Result<std::vector<uint8_t>> read_file_bytes(const std::string& path, uint64_t max_size) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return make_error("cannot open file: " + path);
  const std::streamoff size = f.tellg();
  if (size < 0) return make_error("cannot determine file size: " + path);
  if (static_cast<uint64_t>(size) > max_size) return make_error("file too large: " + path);
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  f.seekg(0);
  if (size > 0 && !f.read(reinterpret_cast<char*>(bytes.data()), size)) return make_error("read failed: " + path);
  return bytes;
}

Result<Image> parse_image(std::vector<uint8_t> bytes) {
  if (bytes.size() >= 4 && bytes[0] == 0x7F && bytes[1] == 'E' && bytes[2] == 'L' && bytes[3] == 'F')
    return parse_elf64(std::move(bytes));
  if (bytes.size() >= 2 && bytes[0] == 'M' && bytes[1] == 'Z') return parse_pe64(std::move(bytes));
  return make_error("unrecognized image format (neither ELF nor PE)", 0);
}

Result<Image> load_image_file(const std::string& path) {
  auto bytes = read_file_bytes(path);
  if (!bytes) return std::unexpected(bytes.error());
  return parse_image(std::move(*bytes));
}

}  // namespace vi::recomp
