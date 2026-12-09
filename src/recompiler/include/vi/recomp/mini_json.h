#pragma once
// Minimal JSON reader (vi::json is writer-only). Strict RFC 8259 subset, depth-limited,
// bounds-checked; used only for small configuration inputs such as --host-features.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vi/recomp/result.h"

namespace vi::recomp::mjson {

struct Node {
  enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string str;
  std::vector<Node> arr;
  std::vector<std::pair<std::string, Node>> obj;

  const Node* get(std::string_view key) const {
    for (const auto& [k, v] : obj)
      if (k == key) return &v;
    return nullptr;
  }
};

Result<Node> parse(std::string_view text);

}  // namespace vi::recomp::mjson
