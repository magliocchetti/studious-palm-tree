#include "vi/core/sha256.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <vector>

#include "vi/core/win.h"

// BCRYPT_SHA256_ALG_HANDLE is a CNG algorithm pseudo-handle (bcrypt.h): no BCryptOpenAlgorithmProvider /
// BCryptCloseAlgorithmProvider pair is needed. With pbHashObject == NULL and cbHashObject == 0, CNG allocates
// the hash object itself and BCryptDestroyHash frees it (BCryptCreateHash docs, available since Windows 7).

namespace vi {
namespace {

constexpr ULONG kDigestBytes = 32;

bool nt_success(NTSTATUS s) { return s >= 0; }  // NT_SUCCESS semantics (ntdef.h is not included by windows.h)

std::string to_hex(const unsigned char* p, size_t n) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string s(n * 2, '0');
  for (size_t i = 0; i < n; ++i) {
    s[2 * i] = kHex[p[i] >> 4];
    s[2 * i + 1] = kHex[p[i] & 0x0F];
  }
  return s;
}

}  // namespace

Sha256::Sha256() {
  BCRYPT_HASH_HANDLE h = nullptr;
  const NTSTATUS s = BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &h, nullptr, 0, nullptr, 0, 0);
  status_ = static_cast<uint32_t>(s);
  if (nt_success(s)) handle_ = h;
  else failed_ = true;
}

Sha256::~Sha256() {
  if (handle_) BCryptDestroyHash(static_cast<BCRYPT_HASH_HANDLE>(handle_));
}

bool Sha256::update(std::span<const std::byte> data) {
  if (!ok() || finished_) return false;
  while (!data.empty()) {
    const size_t n = std::min(data.size(), kSha256BlockBytes);
    // BCryptHashData takes a non-const PUCHAR but only reads the input (_In_reads_bytes_).
    auto* p = reinterpret_cast<PUCHAR>(const_cast<std::byte*>(data.data()));
    const NTSTATUS s = BCryptHashData(static_cast<BCRYPT_HASH_HANDLE>(handle_), p, static_cast<ULONG>(n), 0);
    status_ = static_cast<uint32_t>(s);
    if (!nt_success(s)) {
      failed_ = true;
      return false;
    }
    data = data.subspan(n);
  }
  return true;
}

bool Sha256::update(std::string_view data) { return update(std::as_bytes(std::span<const char>(data.data(), data.size()))); }

std::string Sha256::finish_hex() {
  if (!ok() || finished_) return {};
  finished_ = true;
  unsigned char digest[kDigestBytes] = {};
  const NTSTATUS s = BCryptFinishHash(static_cast<BCRYPT_HASH_HANDLE>(handle_), digest, kDigestBytes, 0);
  status_ = static_cast<uint32_t>(s);
  if (!nt_success(s)) {
    failed_ = true;
    return {};
  }
  return to_hex(digest, kDigestBytes);
}

std::string sha256_hex(std::span<const std::byte> data) {
  Sha256 h;
  h.update(data);
  return h.finish_hex();
}

std::string sha256_hex(std::string_view data) {
  Sha256 h;
  h.update(data);
  return h.finish_hex();
}

std::expected<std::string, Sha256Error> sha256_file(const std::filesystem::path& path) {
  UniqueHandle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
  if (!f) {
    const DWORD e = GetLastError();
    return std::unexpected(Sha256Error{e, "open " + to_utf8(path.wstring()) + ": " + win32_error_string(e)});
  }
  Sha256 h;
  if (!h.ok()) return std::unexpected(Sha256Error{h.last_status(), "BCryptCreateHash(SHA256) failed"});
  std::vector<std::byte> buf(kSha256BlockBytes);
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(f.get(), buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
      const DWORD e = GetLastError();
      return std::unexpected(Sha256Error{e, "read " + to_utf8(path.wstring()) + ": " + win32_error_string(e)});
    }
    if (got == 0) break;
    if (!h.update(std::span<const std::byte>(buf.data(), got)))
      return std::unexpected(Sha256Error{h.last_status(), "BCryptHashData failed"});
  }
  std::string hex = h.finish_hex();
  if (hex.empty()) return std::unexpected(Sha256Error{h.last_status(), "BCryptFinishHash failed"});
  return hex;
}

}  // namespace vi
