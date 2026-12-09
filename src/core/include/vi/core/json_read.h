#pragma once
// Strict RFC 8259 JSON parser (written for this project; no third-party code) into vi::json::Value.
//
//   auto v = vi::json::parse(text);            // std::expected<Value, ParseError>
//   if (!v) log(v.error().message, v.error().offset);
//
// Grammar and limits:
//   * Exactly one JSON value, optionally surrounded by whitespace (space, tab, LF, CR). Anything else
//     after it is an error. No comments, no trailing commas, no single quotes, no NaN/Infinity.
//   * Input must be valid UTF-8 (RFC 8259 section 8.1): overlong forms, surrogate code points and
//     code points above U+10FFFF are rejected. A leading UTF-8 BOM is rejected unless allow_bom is set.
//   * Strings: raw control characters (< 0x20) are rejected; escapes are \" \\ \/ \b \f \n \r \t \uXXXX;
//     \u surrogates must form a valid high+low pair.
//   * Numbers: -?(0|[1-9][0-9]*)(.[0-9]+)?([eE][+-]?[0-9]+)?. A literal without fraction or exponent
//     becomes int64 if it fits, uint64 if it is above INT64_MAX and fits, otherwise double. A literal with a
//     fraction or exponent is always a double; one that overflows or underflows double is rejected.
//   * Nesting deeper than max_depth arrays/objects and inputs larger than max_bytes are rejected. max_depth
//     is clamped to 256 (kHardMaxDepth in json_read.cpp) so the recursive parser cannot overflow the stack.
//   * Duplicate object keys are rejected by default (settings files must be unambiguous). When allowed, the
//     LAST value wins and keeps the position of the first occurrence.
// Every error carries the byte offset of the first byte that cannot start or continue a valid document
// (the input size for an unexpected end of input).
#include <cstddef>
#include <expected>
#include <string>
#include <string_view>

#include "vi/core/json.h"

namespace vi::json {

struct ParseOptions {
  size_t max_depth = 64;
  size_t max_bytes = size_t{64} << 20;  // 64 MiB
  bool reject_duplicate_keys = true;
  bool allow_bom = false;  // skip one leading EF BB BF instead of rejecting it
};

struct ParseError {
  std::string message;
  size_t offset = 0;  // byte offset into the input
};

std::expected<Value, ParseError> parse(std::string_view text, const ParseOptions& options = {});

// "message at byte N" convenience for logs.
std::string to_string(const ParseError& e);

}  // namespace vi::json
