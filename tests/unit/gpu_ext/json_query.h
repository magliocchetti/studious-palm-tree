#pragma once
// Read-side helpers for asserting on vi::json::Value documents produced by vi_gpu_ext probes. Every helper
// accepts a null pointer (a missing member) and then reports "absent".
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

#include "vi/core/json.h"

namespace vi::test_gpu_ext {

inline const vi::json::Value* at(const vi::json::Value& root, std::initializer_list<std::string_view> path) {
  const vi::json::Value* cur = &root;
  for (std::string_view k : path) {
    if (!cur) return nullptr;
    cur = cur->find(k);
  }
  return cur;
}

inline std::optional<bool> as_bool(const vi::json::Value* v) { return v ? v->as_bool() : std::nullopt; }

// Any JSON number (int64, uint64 or double) as a double.
inline std::optional<double> as_num(const vi::json::Value* v) { return v ? v->as_double() : std::nullopt; }

inline std::optional<std::string> as_str(const vi::json::Value* v) {
  if (const std::string* s = v ? v->as_string() : nullptr) return *s;
  return std::nullopt;
}

inline const vi::json::Array* as_array(const vi::json::Value* v) { return v ? v->as_array() : nullptr; }

inline bool flag(const vi::json::Value& root, std::initializer_list<std::string_view> path) {
  return as_bool(at(root, path)).value_or(false);
}

inline double num(const vi::json::Value& root, std::initializer_list<std::string_view> path, double dflt = -1.0) {
  return as_num(at(root, path)).value_or(dflt);
}

}  // namespace vi::test_gpu_ext
