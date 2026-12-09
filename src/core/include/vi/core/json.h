#pragma once
// Minimal, dependency-free JSON document model + serializer used for machine-readable outputs
// (config/hardware_profile.json, analysis manifests, benchmark results). Writer-focused by design;
// parsing of our own outputs is done by Python tooling.
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace vi::json {

class Value;
using Object = std::vector<std::pair<std::string, Value>>;  // insertion-ordered
using Array = std::vector<Value>;

class Value {
 public:
  using Storage = std::variant<std::nullptr_t, bool, int64_t, uint64_t, double, std::string,
                               std::shared_ptr<Array>, std::shared_ptr<Object>>;

  Value() : v_(nullptr) {}
  Value(std::nullptr_t) : v_(nullptr) {}
  Value(bool b) : v_(b) {}
  Value(int i) : v_(static_cast<int64_t>(i)) {}
  Value(long i) : v_(static_cast<int64_t>(i)) {}
  Value(long long i) : v_(static_cast<int64_t>(i)) {}
  Value(unsigned u) : v_(static_cast<uint64_t>(u)) {}
  Value(unsigned long u) : v_(static_cast<uint64_t>(u)) {}
  Value(unsigned long long u) : v_(static_cast<uint64_t>(u)) {}
  Value(double d) : v_(d) {}
  Value(float f) : v_(static_cast<double>(f)) {}
  Value(const char* s) : v_(std::string(s)) {}
  Value(std::string s) : v_(std::move(s)) {}
  Value(std::string_view s) : v_(std::string(s)) {}
  Value(Array a) : v_(std::make_shared<Array>(std::move(a))) {}
  Value(Object o) : v_(std::make_shared<Object>(std::move(o))) {}

  static Value object() { return Value(Object{}); }
  static Value array() { return Value(Array{}); }

  bool is_object() const { return std::holds_alternative<std::shared_ptr<Object>>(v_); }
  bool is_array() const { return std::holds_alternative<std::shared_ptr<Array>>(v_); }

  // Object access: inserts key if missing (converting null -> object).
  Value& operator[](std::string_view key);
  // Array append (converting null -> array).
  Value& push(Value v);

  const Value* find(std::string_view key) const;
  const Storage& storage() const { return v_; }

  std::string dump(int indent = 2) const;

 private:
  void dump_to(std::string& out, int indent, int depth) const;
  Storage v_;
};

std::string escape(std::string_view s);

}  // namespace vi::json
