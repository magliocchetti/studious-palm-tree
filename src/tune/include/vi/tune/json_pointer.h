#pragma once
// JSON Pointer (RFC 6901, https://www.rfc-editor.org/rfc/rfc6901) for the "json_pointer" settings format.
//
// Edits are made on a vi::json::Value::clone() of the document (json.h: copies share containers), so the source
// document is never changed; object member order is kept and a new member is appended at the end.
//   ""            the whole document
//   "/a/b"        member "b" of member "a"
//   "/a~1b"       member "a/b"      ("~1" decodes to '/')
//   "/m~0n"       member "m~n"      ("~0" decodes to '~'; decoding order per RFC 6901 section 4)
//   "/arr/0"      array element 0;  "/arr/-" (set only) appends
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"

namespace vi::tune::jptr {

// Reference tokens of `pointer`, decoded. Errors: no leading '/', '~' not followed by '0' or '1'.
std::expected<std::vector<std::string>, std::string> parse(std::string_view pointer);
// Encodes tokens back into a pointer ("~" -> "~0", "/" -> "~1").
std::string format(const std::vector<std::string>& tokens);

// The referenced value, or nullptr (missing member, index out of range, a scalar in the middle, "-").
const json::Value* resolve(const json::Value& root, std::string_view pointer);

// Returns a deep copy of `root` with the referenced value replaced by `value` (an object member that does not exist
// is appended; its parent must exist). `root` is never modified.
std::expected<json::Value, std::string> set(const json::Value& root, std::string_view pointer, const json::Value& value);

// Settings-file round trip: parse (strict, duplicate keys rejected, a UTF-8 BOM accepted and kept), apply the edits
// in order, serialise with 2-space indentation, round-trip doubles and a trailing newline.
struct Edit {
  std::string pointer;
  json::Value value;
};
std::expected<std::string, std::string> edit_text(std::string_view file_text, const std::vector<Edit>& edits);

// Value at `pointer` in `file_text` (BOM accepted); error when the text does not parse or the pointer is missing.
std::expected<json::Value, std::string> read_value(std::string_view file_text, std::string_view pointer);

}  // namespace vi::tune::jptr
