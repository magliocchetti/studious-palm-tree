#pragma once
// SHA-256 through Windows CNG (bcrypt.dll; FIPS 180-4 implementation shipped with the OS, no third-party
// code). Digests are returned as 64 lowercase hex characters.
//
//   vi::sha256_hex("abc")                    -> "ba7816bf...f20015ad"
//   vi::sha256_file(path)                    -> std::expected<std::string, Sha256Error>, streamed in 64 KiB blocks
//   vi::Sha256 h; h.update(a); h.update(b); h.finish_hex();
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace vi {

struct Sha256Error {
  uint32_t code = 0;    // NTSTATUS (CNG) or Win32 error (file I/O)
  std::string message;
};

// Incremental hasher. Not copyable; finish_hex() may be called once, after which the object is spent.
class Sha256 {
 public:
  Sha256();
  ~Sha256();
  Sha256(const Sha256&) = delete;
  Sha256& operator=(const Sha256&) = delete;

  bool ok() const { return handle_ != nullptr && !failed_; }
  // Feeds bytes (internally chunked so each CNG call takes at most 64 KiB).
  bool update(std::span<const std::byte> data);
  bool update(std::string_view data);
  // Lowercase hex digest, or an empty string if any step failed.
  std::string finish_hex();
  uint32_t last_status() const { return status_; }

 private:
  void* handle_ = nullptr;  // BCRYPT_HASH_HANDLE
  bool failed_ = false;
  bool finished_ = false;
  uint32_t status_ = 0;
};

inline constexpr size_t kSha256BlockBytes = size_t{64} << 10;  // streaming block size

std::string sha256_hex(std::span<const std::byte> data);
std::string sha256_hex(std::string_view data);
std::expected<std::string, Sha256Error> sha256_file(const std::filesystem::path& path);

}  // namespace vi
