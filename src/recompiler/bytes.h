#pragma once
// Private loader helpers: bounds-checked, overflow-safe little-endian reads from untrusted byte buffers,
// plus the bounded warning list the ELF and PE loaders share.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace vi::recomp::detail {

inline bool add_overflows(uint64_t a, uint64_t b) { return a > std::numeric_limits<uint64_t>::max() - b; }
inline bool mul_overflows(uint64_t a, uint64_t b) {
  return b != 0 && a > std::numeric_limits<uint64_t>::max() / b;
}

// printf-style message with up to two integer arguments.
inline std::string fmt(const char* f, unsigned long long a = 0, unsigned long long b = 0) {
  char buf[256];
  std::snprintf(buf, sizeof buf, f, a, b);
  return buf;
}

// Appends a parser warning. Bounded: a hostile file must not be able to make a loader accumulate
// unbounded diagnostics.
inline constexpr size_t kMaxWarnings = 256;
inline void push_warning(std::vector<std::string>& warnings, std::string s) {
  if (warnings.size() < kMaxWarnings) warnings.push_back(std::move(s));
  else if (warnings.size() == kMaxWarnings) warnings.push_back("further warnings suppressed");
}

class ByteReader {
 public:
  ByteReader() = default;
  explicit ByteReader(std::span<const uint8_t> d) : d_(d) {}

  size_t size() const { return d_.size(); }
  std::span<const uint8_t> data() const { return d_; }

  // True if [off, off+len) lies completely inside the buffer (overflow-safe).
  bool in_bounds(uint64_t off, uint64_t len) const { return off <= d_.size() && len <= d_.size() - off; }

  template <class T>
  bool read(uint64_t off, T& out) const {
    static_assert(std::is_trivially_copyable_v<T>);
    if (!in_bounds(off, sizeof(T))) return false;
    std::memcpy(&out, d_.data() + off, sizeof(T));
    return true;
  }

  template <class T>
  std::optional<T> get(uint64_t off) const {
    T v{};
    if (!read(off, v)) return std::nullopt;
    return v;
  }

  // NUL-terminated string at `off`; nullopt if out of bounds or unterminated within max_len bytes.
  std::optional<std::string_view> cstr(uint64_t off, size_t max_len = 4096) const {
    if (off >= d_.size()) return std::nullopt;
    const size_t lim = static_cast<size_t>(std::min<uint64_t>(d_.size() - off, max_len));
    const char* p = reinterpret_cast<const char*>(d_.data()) + off;
    const void* z = std::memchr(p, 0, lim);
    if (!z) return std::nullopt;
    return std::string_view(p, static_cast<size_t>(static_cast<const char*>(z) - p));
  }

  std::span<const uint8_t> sub(uint64_t off, uint64_t len) const {
    if (!in_bounds(off, len)) return {};
    return d_.subspan(static_cast<size_t>(off), static_cast<size_t>(len));
  }

 private:
  std::span<const uint8_t> d_;
};

}  // namespace vi::recomp::detail
