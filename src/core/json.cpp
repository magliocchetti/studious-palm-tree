#include "vi/core/json.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>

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

// ---- typed access -------------------------------------------------------------------------------------

bool Value::is_number() const {
  return std::holds_alternative<int64_t>(v_) || std::holds_alternative<uint64_t>(v_) ||
         std::holds_alternative<double>(v_);
}

std::optional<bool> Value::as_bool() const {
  if (const bool* b = std::get_if<bool>(&v_)) return *b;
  return std::nullopt;
}

std::optional<int64_t> Value::as_int64() const {
  if (const int64_t* i = std::get_if<int64_t>(&v_)) return *i;
  if (const uint64_t* u = std::get_if<uint64_t>(&v_))
    if (*u <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) return static_cast<int64_t>(*u);
  return std::nullopt;
}

std::optional<uint64_t> Value::as_uint64() const {
  if (const uint64_t* u = std::get_if<uint64_t>(&v_)) return *u;
  if (const int64_t* i = std::get_if<int64_t>(&v_))
    if (*i >= 0) return static_cast<uint64_t>(*i);
  return std::nullopt;
}

std::optional<double> Value::as_double() const {
  if (const double* d = std::get_if<double>(&v_)) return *d;
  if (const int64_t* i = std::get_if<int64_t>(&v_)) return static_cast<double>(*i);
  if (const uint64_t* u = std::get_if<uint64_t>(&v_)) return static_cast<double>(*u);
  return std::nullopt;
}

const std::string* Value::as_string() const { return std::get_if<std::string>(&v_); }

const Array* Value::as_array() const {
  if (const auto* a = std::get_if<std::shared_ptr<Array>>(&v_)) return a->get();
  return nullptr;
}

const Object* Value::as_object() const {
  if (const auto* o = std::get_if<std::shared_ptr<Object>>(&v_)) return o->get();
  return nullptr;
}

Array* Value::mutable_array() {
  if (auto* a = std::get_if<std::shared_ptr<Array>>(&v_)) return a->get();
  return nullptr;
}

Object* Value::mutable_object() {
  if (auto* o = std::get_if<std::shared_ptr<Object>>(&v_)) return o->get();
  return nullptr;
}

Value Value::clone() const {
  if (const auto* a = std::get_if<std::shared_ptr<Array>>(&v_)) {
    Array out;
    out.reserve((*a)->size());
    for (const Value& e : **a) out.push_back(e.clone());
    return Value(std::move(out));
  }
  if (const auto* o = std::get_if<std::shared_ptr<Object>>(&v_)) {
    Object out;
    out.reserve((*o)->size());
    for (const auto& [k, e] : **o) out.emplace_back(k, e.clone());
    return Value(std::move(out));
  }
  Value scalar;
  scalar.v_ = v_;  // scalars (including std::string) are value types
  return scalar;
}

bool operator==(const Value& a, const Value& b) {
  const auto& x = a.v_;
  const auto& y = b.v_;
  // Exact integers compare across int64/uint64.
  const auto as_int = [](const Value::Storage& s, bool& neg, uint64_t& mag) {
    if (const int64_t* i = std::get_if<int64_t>(&s)) {
      neg = *i < 0;
      mag = neg ? 0 - static_cast<uint64_t>(*i) : static_cast<uint64_t>(*i);
      return true;
    }
    if (const uint64_t* u = std::get_if<uint64_t>(&s)) {
      neg = false;
      mag = *u;
      return true;
    }
    return false;
  };
  bool na = false, nb = false;
  uint64_t ma = 0, mb = 0;
  const bool ia = as_int(x, na, ma), ib = as_int(y, nb, mb);
  if (ia || ib) return ia && ib && na == nb && ma == mb;
  if (x.index() != y.index()) return false;
  if (const auto* pa = std::get_if<std::shared_ptr<Array>>(&x)) {
    const auto& pb = std::get<std::shared_ptr<Array>>(y);
    if (pa->get() == pb.get()) return true;
    return **pa == *pb;  // std::vector<Value>::operator== uses Value's operator==
  }
  if (const auto* pa = std::get_if<std::shared_ptr<Object>>(&x)) {
    const auto& pb = std::get<std::shared_ptr<Object>>(y);
    if (pa->get() == pb.get()) return true;
    if ((*pa)->size() != pb->size()) return false;
    for (size_t i = 0; i < pb->size(); ++i)
      if ((**pa)[i].first != (*pb)[i].first || !((**pa)[i].second == (*pb)[i].second)) return false;
    return true;
  }
  return x == y;  // null, bool, double (IEEE: NaN != NaN), string
}

// ---- serialization ------------------------------------------------------------------------------------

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

std::string format_double_round_trip(double d) {
  if (!std::isfinite(d)) return "null";
  char buf[64];
  const auto r = std::to_chars(buf, buf + sizeof buf, d);  // shortest round-trip form
  std::string s(buf, r.ptr);
  if (s.find_first_of(".eE") == std::string::npos) s += ".0";
  return s;
}

static void newline(std::string& out, int indent, int depth) {
  if (indent <= 0) return;
  out += '\n';
  out.append(static_cast<size_t>(indent * depth), ' ');
}

void Value::dump_to(std::string& out, const DumpOptions& opt, int depth) const {
  const int indent = opt.indent;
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
          } else if (opt.round_trip_doubles) {
            out += format_double_round_trip(x);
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
            e.dump_to(out, opt, depth + 1);
          }
          if (!x->empty()) newline(out, indent, depth);
          out += ']';
        } else if constexpr (std::is_same_v<T, std::shared_ptr<Object>>) {
          std::vector<const std::pair<std::string, Value>*> members;
          members.reserve(x->size());
          for (const auto& m : *x) members.push_back(&m);
          if (opt.sort_keys)
            std::stable_sort(members.begin(), members.end(),
                             [](const auto* a, const auto* b) { return a->first < b->first; });
          out += '{';
          bool first = true;
          for (const auto* m : members) {
            if (!first) out += ',';
            first = false;
            newline(out, indent, depth + 1);
            out += '"';
            out += escape(m->first);
            out += indent > 0 ? "\": " : "\":";
            m->second.dump_to(out, opt, depth + 1);
          }
          if (!x->empty()) newline(out, indent, depth);
          out += '}';
        }
      },
      v_);
}

std::string Value::dump(int indent) const {
  DumpOptions opt;
  opt.indent = indent;
  return dump(opt);
}

std::string Value::dump(const DumpOptions& opt) const {
  std::string out;
  dump_to(out, opt, 0);
  return out;
}

}  // namespace vi::json
