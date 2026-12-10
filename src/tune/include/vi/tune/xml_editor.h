#pragma once
// Byte-preserving editor for the "xml_value_attr" settings format: settings stored as <Name value="x" /> elements
// (e.g. a game's settings.xml). Written for this project; not a general XML parser.
//
//   * The document is scanned, never re-serialised: set_value() replaces ONLY the code units between the quotes of
//     one element's value attribute, so every other byte (whitespace, comments, attribute order, line ends) stays.
//   * Encodings: UTF-8 with or without BOM (EF BB BF) and UTF-16LE with BOM (FF FE); the BOM and the encoding are
//     kept. UTF-16BE and other encodings are refused.
//   * DOCTYPE and ENTITY declarations (any "<!" other than a comment or CDATA section) are refused, so no entity
//     expansion can happen. Only the five predefined entities and numeric character references are decoded in
//     attribute values (XML 1.0, https://www.w3.org/TR/xml/ section 4.6 and 4.1).
//   * Locators: "Name" (first element with that local name, i.e. the part after any "prefix:") or "Name[N]" (the
//     N-th, 1-based like XPath). The attribute is "value" unless "Name@attr" or "Name[N]@attr" names another.
//   * Malformed input (unterminated tag/comment, mismatched end tag, unquoted attribute) is refused.
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vi::tune::xml {

enum class Encoding : uint8_t { Utf8, Utf8Bom, Utf16LeBom };
const char* to_string(Encoding e);

struct Locator {
  std::string local_name;
  uint32_t occurrence = 1;  // 1-based
  std::string attribute = "value";
};
std::expected<Locator, std::string> parse_locator(std::string_view text);
std::string format_locator(const Locator& l);  // "Name", "Name[2]", "Name[2]@attr" (occurrence 1 and "value" omitted)

// One element that carries the locator's attribute.
struct AttrRef {
  std::string local_name;
  uint32_t occurrence = 0;     // 1-based among elements with this local name
  std::string attribute;       // attribute name
  std::string value;           // decoded, UTF-8
  size_t begin = 0, end = 0;   // code-unit range of the raw value between the quotes
  char16_t quote = u'"';
};

class Document {
 public:
  // Parses `bytes`; error text never contains file paths.
  static std::expected<Document, std::string> parse(std::string bytes);

  Encoding encoding() const { return encoding_; }
  const std::string& bytes() const { return bytes_; }
  // Every attribute of every element, in document order (occurrence counted per local name).
  const std::vector<AttrRef>& attributes() const { return attrs_; }

  std::expected<std::string, std::string> get(const Locator& loc) const;
  // Replaces the attribute's value (UTF-8 in; escaped for the attribute's quote character and encoded in the
  // document's encoding). Nothing outside the value's quotes changes.
  std::expected<void, std::string> set(const Locator& loc, std::string_view value_utf8);

 private:
  const AttrRef* find(const Locator& loc) const;
  std::expected<void, std::string> scan();

  std::string bytes_;
  Encoding encoding_ = Encoding::Utf8;
  size_t bom_bytes_ = 0;
  std::vector<AttrRef> attrs_;
};

// Changed / added / removed attribute values between two versions of a document (learn mode).
struct AttrChange {
  std::string local_name;
  uint32_t occurrence = 0;
  std::string attribute;
  std::optional<std::string> old_value;  // nullopt: added
  std::optional<std::string> new_value;  // nullopt: removed
};
std::vector<AttrChange> diff(const Document& before, const Document& after);

}  // namespace vi::tune::xml
