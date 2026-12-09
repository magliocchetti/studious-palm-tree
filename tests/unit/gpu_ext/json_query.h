#pragma once
// Read-side helpers for asserting on vi::json::Value documents produced by vi_gpu_ext probes.
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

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

inline std::optional<bool> as_bool(const vi::json::Value* v) {
  if (!v) return std::nullopt;
  if (const bool* b = std::get_if<bool>(&v->storage())) return *b;
  return std::nullopt;
}

inline std::optional<double> as_num(const vi::json::Value* v) {
  if (!v) return std::nullopt;
  const auto& s = v->storage();
  if (const auto* i = std::get_if<int64_t>(&s)) return static_cast<double>(*i);
  if (const auto* u = std::get_if<uint64_t>(&s)) return static_cast<double>(*u);
  if (const auto* d = std::get_if<double>(&s)) return *d;
  return std::nullopt;
}

inline std::optional<std::string> as_str(const vi::json::Value* v) {
  if (!v) return std::nullopt;
  if (const auto* s = std::get_if<std::string>(&v->storage())) return *s;
  return std::nullopt;
}

inline const vi::json::Array* as_array(const vi::json::Value* v) {
  if (!v) return nullptr;
  if (const auto* a = std::get_if<std::shared_ptr<vi::json::Array>>(&v->storage())) return a->get();
  return nullptr;
}

inline bool flag(const vi::json::Value& root, std::initializer_list<std::string_view> path) {
  return as_bool(at(root, path)).value_or(false);
}

inline double num(const vi::json::Value& root, std::initializer_list<std::string_view> path, double dflt = -1.0) {
  return as_num(at(root, path)).value_or(dflt);
}

}  // namespace vi::test_gpu_ext
