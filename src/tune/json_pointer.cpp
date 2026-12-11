// RFC 6901 JSON Pointer over vi::json::Value (see vi/tune/json_pointer.h).
#include "vi/tune/json_pointer.h"

#include <charconv>
#include <utility>

#include "vi/core/json_read.h"

namespace vi::tune::jptr {

using json::Value;

std::expected<std::vector<std::string>, std::string> parse(std::string_view pointer) {
  std::vector<std::string> tokens;
  if (pointer.empty()) return tokens;
  if (pointer.front() != '/') return std::unexpected("JSON pointer must be empty or start with '/'");
  size_t i = 1;
  std::string cur;
  while (true) {
    if (i >= pointer.size() || pointer[i] == '/') {
      tokens.push_back(std::move(cur));
      cur.clear();
      if (i >= pointer.size()) break;
      ++i;
      continue;
    }
    const char c = pointer[i];
    if (c == '~') {
      // RFC 6901 section 4: "~1" -> '/', then "~0" -> '~'; a lone '~' or "~x" is an error.
      if (i + 1 >= pointer.size()) return std::unexpected("JSON pointer: '~' at the end of a token");
      const char n = pointer[i + 1];
      if (n == '0') cur.push_back('~');
      else if (n == '1') cur.push_back('/');
      else return std::unexpected("JSON pointer: invalid escape '~" + std::string(1, n) + "'");
      i += 2;
      continue;
    }
    cur.push_back(c);
    ++i;
  }
  return tokens;
}

std::string format(const std::vector<std::string>& tokens) {
  std::string out;
  for (const std::string& t : tokens) {
    out.push_back('/');
    for (char c : t) {
      if (c == '~') out += "~0";
      else if (c == '/') out += "~1";
      else out.push_back(c);
    }
  }
  return out;
}

namespace {

// Array index per RFC 6901 section 4: "0" or [1-9][0-9]*; "-" is handled by the caller.
std::optional<size_t> parse_index(std::string_view t) {
  if (t.empty() || (t.size() > 1 && t.front() == '0')) return std::nullopt;
  for (char c : t)
    if (c < '0' || c > '9') return std::nullopt;
  size_t v = 0;
  const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
  if (r.ec != std::errc() || r.ptr != t.data() + t.size()) return std::nullopt;
  return v;
}

const Value* step(const Value& v, const std::string& token) {
  if (const json::Object* o = v.as_object()) {
    for (const auto& [k, child] : *o)
      if (k == token) return &child;
    return nullptr;
  }
  if (const json::Array* a = v.as_array()) {
    const auto idx = parse_index(token);
    if (!idx || *idx >= a->size()) return nullptr;
    return &(*a)[*idx];
  }
  return nullptr;
}

Value* step_mut(Value& v, const std::string& token) {
  if (json::Object* o = v.mutable_object()) {
    for (auto& [k, child] : *o)
      if (k == token) return &child;
    return nullptr;
  }
  if (json::Array* a = v.mutable_array()) {
    const auto idx = parse_index(token);
    if (!idx || *idx >= a->size()) return nullptr;
    return &(*a)[*idx];
  }
  return nullptr;
}

}  // namespace

const Value* resolve(const Value& root, std::string_view pointer) {
  auto tokens = parse(pointer);
  if (!tokens) return nullptr;
  const Value* cur = &root;
  for (const std::string& t : *tokens) {
    cur = step(*cur, t);
    if (!cur) return nullptr;
  }
  return cur;
}

std::expected<Value, std::string> set(const Value& root, std::string_view pointer, const Value& value) {
  auto tokens = parse(pointer);
  if (!tokens) return std::unexpected(tokens.error());
  if (tokens->empty()) return value.clone();
  Value copy = root.clone();  // never edit the caller's document (shared containers)
  Value* parent = &copy;
  for (size_t i = 0; i + 1 < tokens->size(); ++i) {
    parent = step_mut(*parent, (*tokens)[i]);
    if (!parent) return std::unexpected("JSON pointer '" + std::string(pointer) + "': parent does not exist");
  }
  const std::string& last = tokens->back();
  if (json::Object* o = parent->mutable_object()) {
    for (auto& [k, child] : *o) {
      if (k == last) {
        child = value.clone();  // replaced in place: member order is kept
        return copy;
      }
    }
    o->emplace_back(last, value.clone());
    return copy;
  }
  if (json::Array* a = parent->mutable_array()) {
    if (last == "-") {
      a->push_back(value.clone());
      return copy;
    }
    const auto idx = parse_index(last);
    if (!idx || *idx >= a->size())
      return std::unexpected("JSON pointer '" + std::string(pointer) + "': array index out of range");
    (*a)[*idx] = value.clone();
    return copy;
  }
  return std::unexpected("JSON pointer '" + std::string(pointer) + "': parent is not an object or array");
}

namespace {
constexpr std::string_view kBom = "\xEF\xBB\xBF";

std::expected<Value, std::string> parse_settings(std::string_view text) {
  json::ParseOptions po;
  po.reject_duplicate_keys = true;
  po.allow_bom = true;
  auto v = json::parse(text, po);
  if (!v) return std::unexpected("settings JSON does not parse: " + json::to_string(v.error()));
  return std::move(*v);
}
}  // namespace

std::expected<std::string, std::string> edit_text(std::string_view file_text, const std::vector<Edit>& edits) {
  auto doc = parse_settings(file_text);
  if (!doc) return std::unexpected(doc.error());
  Value cur = std::move(*doc);
  for (const Edit& e : edits) {
    auto next = set(cur, e.pointer, e.value);
    if (!next) return std::unexpected(next.error());
    cur = std::move(*next);
  }
  json::DumpOptions o;
  o.indent = 2;
  o.round_trip_doubles = true;
  std::string out;
  if (file_text.starts_with(kBom)) out += kBom;
  out += cur.dump(o);
  out += "\n";
  return out;
}

std::expected<Value, std::string> read_value(std::string_view file_text, std::string_view pointer) {
  auto doc = parse_settings(file_text);
  if (!doc) return std::unexpected(doc.error());
  const Value* v = resolve(*doc, pointer);
  if (!v) return std::unexpected("JSON pointer '" + std::string(pointer) + "' not found");
  return v->clone();
}

}  // namespace vi::tune::jptr
