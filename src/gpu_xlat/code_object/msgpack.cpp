// MessagePack -> vi::json::Value (see vi/gpu_xlat/msgpack.h). Recursive descent with an explicit depth bound.
#include "vi/gpu_xlat/msgpack.h"

#include <bit>
#include <cstdio>
#include <cstring>
#include <new>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace vi::gpu_xlat::msgpack {
namespace {

class Reader {
 public:
  Reader(std::span<const uint8_t> d, const Options& o) : d_(d), opt_(o) {}

  std::expected<json::Value, Error> document() {
    auto v = value(0);
    if (!v) return v;
    if (pos_ != d_.size()) return err("trailing bytes after the MessagePack object");
    return v;
  }

 private:
  std::unexpected<Error> err(std::string message) const { return std::unexpected(Error{std::move(message), pos_}); }

  bool need(size_t n) const { return n <= d_.size() - pos_; }

  template <class T>
  bool read_be(T& out) {
    if (!need(sizeof(T))) return false;
    T v{};
    std::memcpy(&v, d_.data() + pos_, sizeof(T));
    if constexpr (sizeof(T) > 1) {
      if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    }
    out = v;
    pos_ += sizeof(T);
    return true;
  }

  std::expected<json::Value, Error> str(size_t n) {
    if (!need(n)) return err("string runs past the end of the data");
    std::string s(reinterpret_cast<const char*>(d_.data() + pos_), n);
    pos_ += n;
    return json::Value(std::move(s));
  }

  std::expected<json::Value, Error> bin(size_t n) {
    if (!need(n)) return err("bin runs past the end of the data");
    static constexpr char kHex[] = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
      s += kHex[d_[pos_ + i] >> 4];
      s += kHex[d_[pos_ + i] & 15];
    }
    pos_ += n;
    return json::Value(std::move(s));
  }

  std::unexpected<Error> too_deep() const {
    return err("containers nested deeper than " + std::to_string(opt_.max_depth) + " levels");
  }

  std::expected<json::Value, Error> array(size_t n, size_t depth) {
    if (depth + 1 > opt_.max_depth) return too_deep();
    if (!need(n)) return err("array count exceeds the remaining bytes");  // every element takes >= 1 byte
    json::Array a;
    for (size_t i = 0; i < n; ++i) {
      auto v = value(depth + 1);
      if (!v) return v;
      a.push_back(std::move(*v));
    }
    return json::Value(std::move(a));
  }

  std::expected<json::Value, Error> map(size_t n, size_t depth) {
    if (depth + 1 > opt_.max_depth) return too_deep();
    if (n > (d_.size() - pos_) / 2) return err("map count exceeds the remaining bytes");  // >= 2 bytes per pair
    json::Object o;
    // Duplicate detection through a hash set of the key BYTES (views into the input, which outlives the parse):
    // a linear scan of the keys read so far is O(n^2) - a 16 MiB map of distinct keys would take hours.
    std::unordered_set<std::string_view> seen;
    for (size_t i = 0; i < n; ++i) {
      const size_t key_pos = pos_;
      if (!need(1)) return err("unexpected end of data");
      // Only the str formats are keys (bin also decodes to a std::string - as hex - and is not a key).
      const uint8_t kb = d_[pos_];
      if (!((kb >= 0xa0 && kb <= 0xbf) || kb == 0xd9 || kb == 0xda || kb == 0xdb)) {
        return err("map key is not a string");
      }
      auto k = value(depth + 1);
      if (!k) return k;
      const std::string* ks = k->as_string();
      if (ks == nullptr) {  // unreachable after the format check; kept as a guard
        pos_ = key_pos;
        return err("map key is not a string");
      }
      // str() copied the key's last ks->size() bytes verbatim, ending at pos_.
      const std::string_view raw(reinterpret_cast<const char*>(d_.data() + pos_ - ks->size()), ks->size());
      if (!seen.insert(raw).second) {
        pos_ = key_pos;
        return err("duplicate map key '" + *ks + "'");
      }
      auto v = value(depth + 1);
      if (!v) return v;
      o.emplace_back(*ks, std::move(*v));
    }
    return json::Value(std::move(o));
  }

  // `depth` = number of containers enclosing the value being read; a container read at depth d is level d + 1.
  std::expected<json::Value, Error> value(size_t depth) {
    if (++values_ > opt_.max_values) {
      return err("more than " + std::to_string(opt_.max_values) + " MessagePack values");
    }
    uint8_t b = 0;
    if (!read_be(b)) return err("unexpected end of data");
    if (b <= 0x7f) return json::Value(static_cast<int64_t>(b));                // positive fixint
    if (b >= 0xe0) return json::Value(static_cast<int64_t>(static_cast<int8_t>(b)));  // negative fixint
    if (b >= 0x80 && b <= 0x8f) return map(b & 0x0fu, depth);                  // fixmap
    if (b >= 0x90 && b <= 0x9f) return array(b & 0x0fu, depth);                // fixarray
    if (b >= 0xa0 && b <= 0xbf) return str(b & 0x1fu);                         // fixstr
    uint8_t u8 = 0;
    uint16_t u16 = 0;
    uint32_t u32 = 0;
    uint64_t u64 = 0;
    switch (b) {
      case 0xc0: return json::Value(nullptr);
      case 0xc2: return json::Value(false);
      case 0xc3: return json::Value(true);
      case 0xc4: if (!read_be(u8)) break; return bin(u8);
      case 0xc5: if (!read_be(u16)) break; return bin(u16);
      case 0xc6: if (!read_be(u32)) break; return bin(u32);
      case 0xca: {
        if (!read_be(u32)) break;
        return json::Value(static_cast<double>(std::bit_cast<float>(u32)));
      }
      case 0xcb: {
        if (!read_be(u64)) break;
        return json::Value(std::bit_cast<double>(u64));
      }
      case 0xcc: if (!read_be(u8)) break; return json::Value(static_cast<int64_t>(u8));
      case 0xcd: if (!read_be(u16)) break; return json::Value(static_cast<int64_t>(u16));
      case 0xce: if (!read_be(u32)) break; return json::Value(static_cast<int64_t>(u32));
      case 0xcf: {
        if (!read_be(u64)) break;
        if (u64 <= static_cast<uint64_t>(INT64_MAX)) return json::Value(static_cast<int64_t>(u64));
        return json::Value(u64);
      }
      case 0xd0: if (!read_be(u8)) break; return json::Value(static_cast<int64_t>(static_cast<int8_t>(u8)));
      case 0xd1: if (!read_be(u16)) break; return json::Value(static_cast<int64_t>(static_cast<int16_t>(u16)));
      case 0xd2: if (!read_be(u32)) break; return json::Value(static_cast<int64_t>(static_cast<int32_t>(u32)));
      case 0xd3: if (!read_be(u64)) break; return json::Value(static_cast<int64_t>(u64));
      case 0xd9: if (!read_be(u8)) break; return str(u8);
      case 0xda: if (!read_be(u16)) break; return str(u16);
      case 0xdb: if (!read_be(u32)) break; return str(u32);
      case 0xdc: if (!read_be(u16)) break; return array(u16, depth);
      case 0xdd: if (!read_be(u32)) break; return array(u32, depth);
      case 0xde: if (!read_be(u16)) break; return map(u16, depth);
      case 0xdf: if (!read_be(u32)) break; return map(u32, depth);
      default: {
        --pos_;
        char buf[64];
        std::snprintf(buf, sizeof buf, "unsupported MessagePack type byte 0x%02x", b);
        return err(buf);
      }
    }
    return err("unexpected end of data");
  }

  std::span<const uint8_t> d_;
  const Options& opt_;
  size_t pos_ = 0;
  size_t values_ = 0;
};

}  // namespace

std::expected<json::Value, Error> parse(std::span<const uint8_t> data, const Options& options) {
  if (data.size() > options.max_bytes) {
    return std::unexpected(Error{"MessagePack data larger than " + std::to_string(options.max_bytes) + " bytes", 0});
  }
  if (data.empty()) return std::unexpected(Error{"empty MessagePack data", 0});
  try {
    return Reader(data, options).document();
  } catch (const std::bad_alloc&) {  // limits bound the allocation; this only remains under real memory pressure
    return std::unexpected(Error{"out of memory while decoding MessagePack", 0});
  }
}

}  // namespace vi::gpu_xlat::msgpack
