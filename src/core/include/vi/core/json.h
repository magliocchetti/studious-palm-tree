#pragma once
// Minimal, dependency-free JSON document model + serializer used for machine-readable outputs
// (config/hardware_profile.json, analysis manifests, benchmark results). The strict RFC 8259 parser lives
// in vi/core/json_read.h (vi::json::parse).
//
// ALIASING WARNING: arrays and objects are held through std::shared_ptr, so copying a Value is a SHALLOW
// copy that shares the container. After `Value b = a; b["k"] = x;` the change is visible through `a` as
// well (operator[] and push() mutate the shared container in place). Any code that edits a copy while the
// original must stay unchanged (baseline vs candidate settings, JSON-pointer edits, run specs, ...) MUST
// call clone() first, which makes a deep copy.
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace vi::json {

class Value;
using Object = std::vector<std::pair<std::string, Value>>;  // insertion-ordered
using Array = std::vector<Value>;

struct DumpOptions {
  int indent = 2;  // <= 0: single line, no whitespace
  // false (default, the Phase 0 format): doubles as printf "%.6g" (6 significant digits).
  // true: shortest representation that parses back to the identical double (std::to_chars), always with a
  //       '.' or exponent so the value re-parses as a double, never as an integer.
  bool round_trip_doubles = false;
  // Object members in byte-wise ascending key order instead of insertion order (canonical output).
  bool sort_keys = false;
};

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

  bool is_null() const { return std::holds_alternative<std::nullptr_t>(v_); }
  bool is_bool() const { return std::holds_alternative<bool>(v_); }
  bool is_number() const;  // int64, uint64 or double
  bool is_string() const { return std::holds_alternative<std::string>(v_); }
  bool is_object() const { return std::holds_alternative<std::shared_ptr<Object>>(v_); }
  bool is_array() const { return std::holds_alternative<std::shared_ptr<Array>>(v_); }

  // Typed accessors. Scalars return nullopt on a type mismatch; containers/strings return nullptr.
  //   as_int64 : an int64, or a uint64 <= INT64_MAX.     as_uint64 : a uint64, or an int64 >= 0.
  //   as_double: any number (integers converted).        Doubles are never narrowed to integers.
  std::optional<bool> as_bool() const;
  std::optional<int64_t> as_int64() const;
  std::optional<uint64_t> as_uint64() const;
  std::optional<double> as_double() const;
  const std::string* as_string() const;
  const Array* as_array() const;
  const Object* as_object() const;
  // Mutable container access (nullptr on a type mismatch). Mutates the SHARED container: see the aliasing
  // warning at the top of this header.
  Array* mutable_array();
  Object* mutable_object();

  // Deep copy: the result shares no container with *this.
  Value clone() const;

  // Object access: inserts key if missing (converting null -> object).
  Value& operator[](std::string_view key);
  // Array append (converting null -> array).
  Value& push(Value v);

  const Value* find(std::string_view key) const;
  const Storage& storage() const { return v_; }

  std::string dump(int indent = 2) const;
  std::string dump(const DumpOptions& opt) const;

  // Deep structural equality (hidden friend: found only when a Value is involved). Numbers compare by
  // kind AND value: int64 5 == uint64 5 (both exact integers), but int64 1 != double 1.0. Object members
  // compare in order.
  friend bool operator==(const Value& a, const Value& b);

 private:
  void dump_to(std::string& out, const DumpOptions& opt, int depth) const;
  Storage v_;
};

std::string escape(std::string_view s);

// Shortest round-trip text for a finite double (std::to_chars), with ".0" appended when the result would
// otherwise read as an integer. Non-finite values have no JSON representation: returns "null".
std::string format_double_round_trip(double d);

}  // namespace vi::json
