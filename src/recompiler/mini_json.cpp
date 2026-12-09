#include "vi/recomp/mini_json.h"

#include <charconv>
#include <cstdlib>

namespace vi::recomp::mjson {
namespace {

class Parser {
 public:
  explicit Parser(std::string_view s) : s_(s) {}

  Result<Node> document() {
    Node n;
    if (auto e = value(n, 0); !e) return std::unexpected(e.error());
    ws();
    if (p_ != s_.size()) return make_error("trailing characters after JSON value", p_);
    return n;
  }

 private:
  void ws() {
    while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\n' || s_[p_] == '\r')) ++p_;
  }
  bool eat(char c) {
    ws();
    if (p_ < s_.size() && s_[p_] == c) {
      ++p_;
      return true;
    }
    return false;
  }
  bool literal(std::string_view lit) {
    if (s_.substr(p_, lit.size()) == lit) {
      p_ += lit.size();
      return true;
    }
    return false;
  }

  Result<void> value(Node& out, int depth) {
    if (depth > 64) return make_error("JSON nesting too deep", p_);
    ws();
    if (p_ >= s_.size()) return make_error("unexpected end of JSON", p_);
    const char c = s_[p_];
    if (c == '{') return object(out, depth);
    if (c == '[') return array(out, depth);
    if (c == '"') {
      out.type = Node::Type::String;
      return string(out.str);
    }
    if (literal("true")) {
      out.type = Node::Type::Bool;
      out.boolean = true;
      return {};
    }
    if (literal("false")) {
      out.type = Node::Type::Bool;
      return {};
    }
    if (literal("null")) {
      out.type = Node::Type::Null;
      return {};
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      size_t q = p_;
      while (q < s_.size() && (std::string_view("+-.eE0123456789").find(s_[q]) != std::string_view::npos)) ++q;
      std::string tmp(s_.substr(p_, q - p_));
      char* end = nullptr;
      out.number = std::strtod(tmp.c_str(), &end);
      if (end != tmp.c_str() + tmp.size()) return make_error("bad JSON number", p_);
      out.type = Node::Type::Number;
      p_ = q;
      return {};
    }
    return make_error("unexpected character in JSON", p_);
  }

  Result<void> string(std::string& out) {
    ++p_;  // opening quote
    while (p_ < s_.size()) {
      const char c = s_[p_++];
      if (c == '"') return {};
      if (static_cast<unsigned char>(c) < 0x20) return make_error("control character in JSON string", p_);
      if (c != '\\') {
        out += c;
        continue;
      }
      if (p_ >= s_.size()) break;
      const char e = s_[p_++];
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
          if (p_ + 4 > s_.size()) return make_error("truncated \\u escape", p_);
          unsigned v = 0;
          auto [ptr, ec] = std::from_chars(s_.data() + p_, s_.data() + p_ + 4, v, 16);
          if (ec != std::errc{} || ptr != s_.data() + p_ + 4) return make_error("bad \\u escape", p_);
          p_ += 4;
          // Feature names are ASCII; encode BMP code points as UTF-8 (surrogates passed through as-is).
          if (v < 0x80) out += static_cast<char>(v);
          else if (v < 0x800) {
            out += static_cast<char>(0xC0 | (v >> 6));
            out += static_cast<char>(0x80 | (v & 0x3F));
          } else {
            out += static_cast<char>(0xE0 | (v >> 12));
            out += static_cast<char>(0x80 | ((v >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (v & 0x3F));
          }
          break;
        }
        default: return make_error("bad escape in JSON string", p_);
      }
    }
    return make_error("unterminated JSON string", p_);
  }

  Result<void> array(Node& out, int depth) {
    out.type = Node::Type::Array;
    ++p_;
    if (eat(']')) return {};
    for (;;) {
      Node n;
      if (auto e = value(n, depth + 1); !e) return e;
      out.arr.push_back(std::move(n));
      if (eat(',')) continue;
      if (eat(']')) return {};
      return make_error("expected ',' or ']' in JSON array", p_);
    }
  }

  Result<void> object(Node& out, int depth) {
    out.type = Node::Type::Object;
    ++p_;
    if (eat('}')) return {};
    for (;;) {
      ws();
      if (p_ >= s_.size() || s_[p_] != '"') return make_error("expected string key in JSON object", p_);
      std::string key;
      if (auto e = string(key); !e) return e;
      if (!eat(':')) return make_error("expected ':' in JSON object", p_);
      Node n;
      if (auto e = value(n, depth + 1); !e) return e;
      out.obj.emplace_back(std::move(key), std::move(n));
      if (eat(',')) continue;
      if (eat('}')) return {};
      return make_error("expected ',' or '}' in JSON object", p_);
    }
  }

  std::string_view s_;
  size_t p_ = 0;
};

}  // namespace

Result<Node> parse(std::string_view text) { return Parser(text).document(); }

}  // namespace vi::recomp::mjson
