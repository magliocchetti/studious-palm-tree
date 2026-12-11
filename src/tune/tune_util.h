#pragma once
// Small helpers shared by the vi_tune sources. Private to src/tune: the public API is include/vi/tune.
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vi/core/json.h"
#include "vi/tune/manifest.h"
#include "vi/tune/stats.h"

namespace vi::tune::detail {

// Lower-cased copy, std::towlower per code unit (image names, file extensions).
inline std::wstring lower(std::wstring s) {
  for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
  return s;
}

// `d` as a JSON number, or null when it is not finite (JSON has no NaN or infinity).
inline json::Value num(double d) { return std::isfinite(d) ? json::Value(d) : json::Value(); }

// The number at the nested object keys `path`; NaN when a key is missing or the value is not a number.
inline double get_num(const json::Value& v, std::initializer_list<std::string_view> path) {
  const json::Value* cur = &v;
  for (std::string_view key : path) {
    cur = cur->find(key);
    if (!cur) return std::numeric_limits<double>::quiet_NaN();
  }
  const auto d = cur->is_number() ? cur->as_double() : std::nullopt;
  return d ? *d : std::numeric_limits<double>::quiet_NaN();
}

// Median of the finite values; NaN when there are none.
inline double finite_median(std::vector<double> v) {
  v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return !std::isfinite(x); }), v.end());
  return vi::tune::stats::median(std::move(v));
}

// The JSON form of a settings delta: [[knob, value], ...] in delta order.
inline json::Value delta_to_json(const SettingsDelta& d) {
  json::Value a = json::Value::array();
  for (const auto& [k, v] : d) {
    json::Value e = json::Value::array();
    e.push(k);
    e.push(v.clone());
    a.push(std::move(e));
  }
  return a;
}

// The inverse of delta_to_json; nullopt when an entry is not a [string, value] pair.
inline std::optional<SettingsDelta> delta_from_json(const json::Array& a) {
  SettingsDelta d;
  for (const json::Value& e : a) {
    const json::Array* pair = e.as_array();
    if (!pair || pair->size() != 2 || !(*pair)[0].as_string()) return std::nullopt;
    d.emplace_back(*(*pair)[0].as_string(), (*pair)[1].clone());
  }
  return d;
}

}  // namespace vi::tune::detail
