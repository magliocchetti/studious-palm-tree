#include "vi/core/json.h"

#include <cmath>
#include <cstdio>

namespace vi::json {

Value& Value::operator[](std::string_view key) {
  if (std::holds_alternative<std::nullptr_t>(v_)) v_ = std::make_shared<Object>();
  auto& obj = *std::get<std::shared_ptr<Object>>(v_);
  for (auto& [k, val] : obj)
    if (k == key) return val;
  obj.emplace_back(std::string(key), Value{});
  return obj.back().second;
}

Value& Value::push(Value v) {
  if (std::holds_alternative<std::nullptr_t>(v_)) v_ = std::make_shared<Array>();
  auto& arr = *std::get<std::shared_ptr<Array>>(v_);
  arr.push_back(std::move(v));
  return arr.back();
}

const Value* Value::find(std::string_view key) const {
  if (!is_object()) return nullptr;
  for (const auto& [k, val] : *std::get<std::shared_ptr<Object>>(v_))
    if (k == key) return &val;
  return nullptr;
}

std::string escape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 2);
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out;
}

static void newline(std::string& out, int indent, int depth) {
  if (indent <= 0) return;
  out += '\n';
  out.append(static_cast<size_t>(indent * depth), ' ');
}

void Value::dump_to(std::string& out, int indent, int depth) const {
  std::visit(
      [&](const auto& x) {
        using T = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<T, std::nullptr_t>) {
          out += "null";
        } else if constexpr (std::is_same_v<T, bool>) {
          out += x ? "true" : "false";
        } else if constexpr (std::is_same_v<T, int64_t> || std::is_same_v<T, uint64_t>) {
          out += std::to_string(x);
        } else if constexpr (std::is_same_v<T, double>) {
          if (!std::isfinite(x)) {
            out += "null";
          } else {
            char buf[64];
            std::snprintf(buf, sizeof buf, "%.6g", x);
            out += buf;
          }
        } else if constexpr (std::is_same_v<T, std::string>) {
          out += '"';
          out += escape(x);
          out += '"';
        } else if constexpr (std::is_same_v<T, std::shared_ptr<Array>>) {
          out += '[';
          bool first = true;
          for (const auto& e : *x) {
            if (!first) out += ',';
            first = false;
            newline(out, indent, depth + 1);
            e.dump_to(out, indent, depth + 1);
          }
          if (!x->empty()) newline(out, indent, depth);
          out += ']';
        } else if constexpr (std::is_same_v<T, std::shared_ptr<Object>>) {
          out += '{';
          bool first = true;
          for (const auto& [k, e] : *x) {
            if (!first) out += ',';
            first = false;
            newline(out, indent, depth + 1);
            out += '"';
            out += escape(k);
            out += indent > 0 ? "\": " : "\":";
            e.dump_to(out, indent, depth + 1);
          }
          if (!x->empty()) newline(out, indent, depth);
          out += '}';
        }
      },
      v_);
}

std::string Value::dump(int indent) const {
  std::string out;
  dump_to(out, indent, 0);
  return out;
}

}  // namespace vi::json
