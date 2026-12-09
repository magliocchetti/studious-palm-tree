// Strict RFC 8259 JSON parser. Written from the RFC grammar (https://www.rfc-editor.org/rfc/rfc8259) and
// the UTF-8 well-formedness table of RFC 3629 section 4; no third-party code.
#include "vi/core/json_read.h"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace vi::json {
namespace {

// Recursion bound: each nesting level is one value() plus one array()/object() frame. Callers asking for more
// than this are clamped so a hostile document cannot exhaust the 1 MiB default thread stack. Measured with
// MSVC 14.51 x64 at review time: an unoptimized /Od /RTC1 build overflows that stack between 384 and 512 nested
// objects (an /O2 build handles 1024), so 256 keeps a margin of more than 1.5x in every configuration.
constexpr size_t kHardMaxDepth = 256;

bool is_digit(char c) { return c >= '0' && c <= '9'; }

int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

void append_utf8(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

std::string describe_byte(unsigned char c) {
  char buf[32];
  if (c >= 0x20 && c < 0x7F)
    std::snprintf(buf, sizeof buf, "'%c'", static_cast<char>(c));
  else
    std::snprintf(buf, sizeof buf, "byte 0x%02X", static_cast<unsigned>(c));
  return buf;
}

class Parser {
 public:
  Parser(std::string_view s, const ParseOptions& o)
      : s_(s), max_depth_(o.max_depth < kHardMaxDepth ? o.max_depth : kHardMaxDepth), opt_(o) {}

  std::expected<Value, ParseError> run() {
    if (s_.size() > opt_.max_bytes)
      return std::unexpected(ParseError{"input is " + std::to_string(s_.size()) + " bytes, larger than max_bytes (" +
                                            std::to_string(opt_.max_bytes) + ")",
                                        opt_.max_bytes});
    if (s_.size() >= 3 && static_cast<unsigned char>(s_[0]) == 0xEF && static_cast<unsigned char>(s_[1]) == 0xBB &&
        static_cast<unsigned char>(s_[2]) == 0xBF) {
      if (!opt_.allow_bom) return std::unexpected(ParseError{"UTF-8 byte order mark not allowed", 0});
      i_ = 3;
    }
    Value v;
    if (!value(v, 0)) return std::unexpected(err_);
    skip_ws();
    if (i_ != s_.size()) {
      fail(i_, "unexpected " + describe_byte(static_cast<unsigned char>(s_[i_])) + " after the JSON value");
      return std::unexpected(err_);
    }
    return v;
  }

 private:
  bool fail(size_t at, std::string msg) {
    err_ = ParseError{std::move(msg), at};
    return false;
  }
  bool eof() const { return i_ >= s_.size(); }
  char peek() const { return s_[i_]; }

  void skip_ws() {
    while (!eof()) {
      const char c = peek();
      if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
      ++i_;
    }
  }

  bool value(Value& out, size_t depth) {
    skip_ws();
    if (eof()) return fail(s_.size(), "unexpected end of input, expected a value");
    const char c = peek();
    switch (c) {
      case '{':
      case '[':
        if (depth + 1 > max_depth_)
          return fail(i_, "nesting deeper than max_depth (" + std::to_string(max_depth_) + ")");
        return c == '{' ? object(out, depth + 1) : array(out, depth + 1);
      case '"': {
        std::string str;
        if (!string(str)) return false;
        out = Value(std::move(str));
        return true;
      }
      case 't': return literal("true", Value(true), out);
      case 'f': return literal("false", Value(false), out);
      case 'n': return literal("null", Value(nullptr), out);
      default:
        if (c == '-' || is_digit(c)) return number(out);
        return fail(i_, "unexpected " + describe_byte(static_cast<unsigned char>(c)) + ", expected a value");
    }
  }

  bool literal(std::string_view word, Value v, Value& out) {
    for (size_t k = 0; k < word.size(); ++k, ++i_) {
      if (eof()) return fail(s_.size(), "unexpected end of input in literal '" + std::string(word) + "'");
      if (peek() != word[k]) return fail(i_, "invalid literal (expected '" + std::string(word) + "')");
    }
    out = std::move(v);
    return true;
  }

  bool number(Value& out) {
    const size_t start = i_;
    bool negative = false;
    if (peek() == '-') {
      negative = true;
      ++i_;
    }
    if (eof()) return fail(s_.size(), "unexpected end of input in number");
    if (peek() == '0') {
      ++i_;
    } else if (is_digit(peek())) {
      while (!eof() && is_digit(peek())) ++i_;
    } else {
      return fail(i_, "expected a digit");
    }
    bool integer = true;
    if (!eof() && peek() == '.') {
      ++i_;
      if (eof()) return fail(s_.size(), "unexpected end of input after decimal point");
      if (!is_digit(peek())) return fail(i_, "expected a digit after the decimal point");
      while (!eof() && is_digit(peek())) ++i_;
      integer = false;
    }
    if (!eof() && (peek() == 'e' || peek() == 'E')) {
      ++i_;
      if (!eof() && (peek() == '+' || peek() == '-')) ++i_;
      if (eof()) return fail(s_.size(), "unexpected end of input in exponent");
      if (!is_digit(peek())) return fail(i_, "expected a digit in the exponent");
      while (!eof() && is_digit(peek())) ++i_;
      integer = false;
    }
    const char* first = s_.data() + start;
    const char* last = s_.data() + i_;
    if (integer) {
      if (negative) {
        int64_t v = 0;
        const auto r = std::from_chars(first, last, v);
        if (r.ec == std::errc{} && r.ptr == last) {
          out = Value(static_cast<long long>(v));
          return true;
        }
      } else {
        uint64_t u = 0;
        const auto r = std::from_chars(first, last, u);
        if (r.ec == std::errc{} && r.ptr == last) {
          if (u <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
            out = Value(static_cast<long long>(u));
          else
            out = Value(static_cast<unsigned long long>(u));
          return true;
        }
      }
      // Integer literal outside the 64-bit ranges: falls through to double.
    }
    double d = 0;
    const auto r = std::from_chars(first, last, d);
    if (r.ec == std::errc::result_out_of_range) return fail(start, "number out of range for a double");
    if (r.ec != std::errc{} || r.ptr != last) return fail(start, "malformed number");
    out = Value(d);
    return true;
  }

  // 4 hex digits at s_[at..at+3] -> cp. On failure reports the offset of the offending byte.
  bool hex4(size_t at, uint32_t& cp) {
    cp = 0;
    for (size_t k = 0; k < 4; ++k) {
      if (at + k >= s_.size()) return fail(s_.size(), "unexpected end of input in \\u escape");
      const int h = hex_value(s_[at + k]);
      if (h < 0) return fail(at + k, "invalid hex digit in \\u escape");
      cp = (cp << 4) | static_cast<uint32_t>(h);
    }
    return true;
  }

  // Validates one multi-byte UTF-8 sequence starting at i_ (RFC 3629 section 4) and returns its length.
  bool utf8_sequence(size_t& len) {
    const auto b = [&](size_t k) { return static_cast<unsigned char>(s_[i_ + k]); };
    const unsigned char c0 = b(0);
    unsigned char lo = 0x80, hi = 0xBF;  // allowed range of the second byte
    if (c0 >= 0xC2 && c0 <= 0xDF) {
      len = 2;
    } else if (c0 == 0xE0) {
      len = 3;
      lo = 0xA0;  // no overlong 3-byte forms
    } else if ((c0 >= 0xE1 && c0 <= 0xEC) || c0 == 0xEE || c0 == 0xEF) {
      len = 3;
    } else if (c0 == 0xED) {
      len = 3;
      hi = 0x9F;  // excludes UTF-16 surrogates U+D800..U+DFFF
    } else if (c0 == 0xF0) {
      len = 4;
      lo = 0x90;  // no overlong 4-byte forms
    } else if (c0 >= 0xF1 && c0 <= 0xF3) {
      len = 4;
    } else if (c0 == 0xF4) {
      len = 4;
      hi = 0x8F;  // nothing above U+10FFFF
    } else {
      return fail(i_, "invalid UTF-8 lead byte 0x" + hex_byte(c0));
    }
    for (size_t k = 1; k < len; ++k) {
      if (i_ + k >= s_.size()) return fail(s_.size(), "unexpected end of input in a UTF-8 sequence");
      const unsigned char ck = b(k);
      const unsigned char klo = k == 1 ? lo : 0x80, khi = k == 1 ? hi : 0xBF;
      if (ck < klo || ck > khi) return fail(i_ + k, "invalid UTF-8 continuation byte 0x" + hex_byte(ck));
    }
    return true;
  }

  static std::string hex_byte(unsigned char c) {
    char buf[4];
    std::snprintf(buf, sizeof buf, "%02X", static_cast<unsigned>(c));
    return buf;
  }

  bool string(std::string& out) {
    ++i_;  // opening quote
    for (;;) {
      if (eof()) return fail(s_.size(), "unterminated string");
      const unsigned char c = static_cast<unsigned char>(peek());
      if (c == '"') {
        ++i_;
        return true;
      }
      if (c == '\\') {
        const size_t esc = i_;
        ++i_;
        if (eof()) return fail(s_.size(), "unterminated string");
        const char e = peek();
        switch (e) {
          case '"': out += '"'; break;
          case '\\': out += '\\'; break;
          case '/': out += '/'; break;
          case 'b': out += '\b'; break;
          case 'f': out += '\f'; break;
          case 'n': out += '\n'; break;
          case 'r': out += '\r'; break;
          case 't': out += '\t'; break;
          case 'u': {
            uint32_t cp = 0;
            if (!hex4(i_ + 1, cp)) return false;
            i_ += 5;  // 'u' + 4 hex digits
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              if (i_ + 1 < s_.size() && s_[i_] == '\\' && s_[i_ + 1] == 'u') {
                uint32_t low = 0;
                if (!hex4(i_ + 2, low)) return false;
                if (low < 0xDC00 || low > 0xDFFF) return fail(esc, "high surrogate not followed by a low surrogate");
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                i_ += 6;
              } else {
                return fail(esc, "unpaired high surrogate");
              }
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
              return fail(esc, "unpaired low surrogate");
            }
            append_utf8(out, cp);
            continue;  // i_ already advanced past the escape
          }
          default: return fail(esc, "invalid escape sequence \\" + std::string(1, e));
        }
        ++i_;
        continue;
      }
      if (c < 0x20) return fail(i_, "unescaped control character in string");
      if (c < 0x80) {
        out += static_cast<char>(c);
        ++i_;
        continue;
      }
      size_t len = 0;
      if (!utf8_sequence(len)) return false;
      out.append(s_.substr(i_, len));
      i_ += len;
    }
  }

  bool array(Value& out, size_t depth) {
    ++i_;  // '['
    Array arr;
    skip_ws();
    if (!eof() && peek() == ']') {
      ++i_;
      out = Value(std::move(arr));
      return true;
    }
    for (;;) {
      Value v;
      if (!value(v, depth)) return false;
      arr.push_back(std::move(v));
      skip_ws();
      if (eof()) return fail(s_.size(), "unexpected end of input, expected ',' or ']'");
      if (peek() == ',') {
        ++i_;
        continue;
      }
      if (peek() == ']') {
        ++i_;
        break;
      }
      return fail(i_, "unexpected " + describe_byte(static_cast<unsigned char>(peek())) + ", expected ',' or ']'");
    }
    out = Value(std::move(arr));
    return true;
  }

  bool object(Value& out, size_t depth) {
    ++i_;  // '{'
    Object obj;
    std::unordered_map<std::string, size_t> index;  // built once the object grows past a few members
    constexpr size_t kLinearScanMax = 8;
    const auto find_key = [&](const std::string& key) -> size_t {
      if (obj.size() <= kLinearScanMax) {
        for (size_t k = 0; k < obj.size(); ++k)
          if (obj[k].first == key) return k;
        return SIZE_MAX;
      }
      if (index.size() != obj.size()) {
        index.clear();
        for (size_t k = 0; k < obj.size(); ++k) index.emplace(obj[k].first, k);
      }
      const auto it = index.find(key);
      return it == index.end() ? SIZE_MAX : it->second;
    };
    skip_ws();
    if (!eof() && peek() == '}') {
      ++i_;
      out = Value(std::move(obj));
      return true;
    }
    for (;;) {
      skip_ws();
      if (eof()) return fail(s_.size(), "unexpected end of input, expected an object key");
      if (peek() != '"')
        return fail(i_, "unexpected " + describe_byte(static_cast<unsigned char>(peek())) + ", expected a string key");
      const size_t key_at = i_;
      std::string key;
      if (!string(key)) return false;
      skip_ws();
      if (eof()) return fail(s_.size(), "unexpected end of input, expected ':'");
      if (peek() != ':')
        return fail(i_, "unexpected " + describe_byte(static_cast<unsigned char>(peek())) + ", expected ':'");
      ++i_;
      Value v;
      if (!value(v, depth)) return false;
      const size_t existing = find_key(key);
      if (existing != SIZE_MAX) {
        if (opt_.reject_duplicate_keys) return fail(key_at, "duplicate object key \"" + escape(key) + "\"");
        obj[existing].second = std::move(v);
      } else {
        obj.emplace_back(std::move(key), std::move(v));
        if (!index.empty()) index.emplace(obj.back().first, obj.size() - 1);
      }
      skip_ws();
      if (eof()) return fail(s_.size(), "unexpected end of input, expected ',' or '}'");
      if (peek() == ',') {
        ++i_;
        continue;
      }
      if (peek() == '}') {
        ++i_;
        break;
      }
      return fail(i_, "unexpected " + describe_byte(static_cast<unsigned char>(peek())) + ", expected ',' or '}'");
    }
    out = Value(std::move(obj));
    return true;
  }

  std::string_view s_;
  size_t i_ = 0;
  size_t max_depth_;
  const ParseOptions& opt_;
  ParseError err_;
};

}  // namespace

std::expected<Value, ParseError> parse(std::string_view text, const ParseOptions& options) {
  return Parser(text, options).run();
}

std::string to_string(const ParseError& e) { return e.message + " at byte " + std::to_string(e.offset); }

}  // namespace vi::json
