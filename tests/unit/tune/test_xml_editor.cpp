// xml_value_attr editor: byte preservation, encodings, refusal of DTD constructs. Correctness only.
#include <string>

#include "vi/core/test.h"
#include "vi/core/win.h"
#include "vi/tune/xml_editor.h"

using namespace vi::tune;

namespace {

// A settings file in the <Name value="x" /> style: comments, CRLF line ends, attribute order and odd spacing must all
// survive an edit untouched. Element names are made up for the test (no game data).
const std::string kDoc =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n"
    "<Settings>\r\n"
    "  <!-- graphics -->\r\n"
    "  <Graphics>\r\n"
    "    <Quality value=\"2\" />\r\n"
    "    <Scale   value='1.000000'/>\r\n"
    "    <Quality value=\"3\" />\r\n"
    "    <ns:Mode other=\"x\" value=\"a&amp;b\" />\r\n"
    "  </Graphics>\r\n"
    "  <Text>free &lt;text&gt; here</Text>\r\n"
    "</Settings>\r\n";

std::string to_utf16le_bom(const std::string& utf8) {
  const std::wstring w = vi::to_wide(utf8);
  std::string out = "\xFF\xFE";
  for (wchar_t c : w) {
    out.push_back(static_cast<char>(static_cast<uint16_t>(c) & 0xFF));
    out.push_back(static_cast<char>(static_cast<uint16_t>(c) >> 8));
  }
  return out;
}

}  // namespace

VI_TEST(xml_noop_round_trip_identical_bytes) {
  auto d = xml::Document::parse(kDoc);
  VI_REQUIRE(d.has_value());
  VI_CHECK(d->bytes() == kDoc);
  VI_CHECK(d->encoding() == xml::Encoding::Utf8);
  // Setting a value to what it already is changes nothing.
  VI_REQUIRE(d->set(*xml::parse_locator("Quality"), "2").has_value());
  VI_CHECK(d->bytes() == kDoc);
  VI_REQUIRE(d->set(*xml::parse_locator("Mode"), "a&b").has_value());
  VI_CHECK(d->bytes() == kDoc);
}

VI_TEST(xml_one_value_change_touches_only_those_bytes) {
  auto d = xml::Document::parse(kDoc);
  VI_REQUIRE(d.has_value());
  VI_REQUIRE(d->set(*xml::parse_locator("Quality[2]"), "10").has_value());
  const std::string& after = d->bytes();
  const std::string expected_change_from = "<Quality value=\"3\" />";
  const size_t pos = kDoc.find(expected_change_from);
  VI_REQUIRE(pos != std::string::npos);
  const size_t vpos = pos + std::string("<Quality value=\"").size();
  // Prefix before the value and suffix after it are byte-identical; only "3" became "10".
  VI_CHECK(after.substr(0, vpos) == kDoc.substr(0, vpos));
  VI_CHECK(after.substr(vpos, 2) == "10");
  VI_CHECK(after.substr(vpos + 2) == kDoc.substr(vpos + 1));
  VI_CHECK_EQ(after.size(), kDoc.size() + 1);
  // The first occurrence is untouched; the second reads back.
  VI_CHECK(*d->get(*xml::parse_locator("Quality")) == "2");
  VI_CHECK(*d->get(*xml::parse_locator("Quality[2]")) == "10");
}

VI_TEST(xml_single_quotes_entities_and_namespaces) {
  auto d = xml::Document::parse(kDoc);
  VI_REQUIRE(d.has_value());
  VI_CHECK(*d->get(*xml::parse_locator("Scale")) == "1.000000");
  VI_CHECK(*d->get(*xml::parse_locator("Mode")) == "a&b");            // prefix stripped, &amp; decoded
  VI_CHECK(*d->get(*xml::parse_locator("Mode@other")) == "x");
  // A value with markup characters is escaped for its quote character.
  VI_REQUIRE(d->set(*xml::parse_locator("Scale"), "a'b<c").has_value());
  VI_CHECK(d->bytes().find("<Scale   value='a&apos;b&lt;c'/>") != std::string::npos);
  VI_CHECK(*d->get(*xml::parse_locator("Scale")) == "a'b<c");
  VI_REQUIRE(d->set(*xml::parse_locator("Mode"), "\"q\"").has_value());
  VI_CHECK(d->bytes().find("value=\"&quot;q&quot;\"") != std::string::npos);
  // Numeric character references decode (XML 1.0 section 4.1).
  auto n = xml::Document::parse("<a><b value=\"&#65;&#x42;\"/></a>");
  VI_REQUIRE(n.has_value());
  VI_CHECK(*n->get(*xml::parse_locator("b")) == "AB");
}

VI_TEST(xml_utf8_bom_kept) {
  const std::string doc = "\xEF\xBB\xBF<r><v value=\"1\"/></r>";
  auto d = xml::Document::parse(doc);
  VI_REQUIRE(d.has_value());
  VI_CHECK(d->encoding() == xml::Encoding::Utf8Bom);
  VI_REQUIRE(d->set(*xml::parse_locator("v"), "2").has_value());
  VI_CHECK(d->bytes() == "\xEF\xBB\xBF<r><v value=\"2\"/></r>");
}

VI_TEST(xml_utf16le_bom_kept) {
  const std::string utf8 = "<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n<r>\r\n  <v value=\"1\" />\r\n  <w value=\"\xC3\xA9t\xC3\xA9\" />\r\n</r>\r\n";
  const std::string doc = to_utf16le_bom(utf8);
  auto d = xml::Document::parse(doc);
  VI_REQUIRE(d.has_value());
  VI_CHECK(d->encoding() == xml::Encoding::Utf16LeBom);
  VI_CHECK(*d->get(*xml::parse_locator("w")) == "\xC3\xA9t\xC3\xA9");  // decoded to UTF-8
  VI_CHECK(d->bytes() == doc);
  VI_REQUIRE(d->set(*xml::parse_locator("v"), "42").has_value());
  const std::string expected = to_utf16le_bom("<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n<r>\r\n  <v value=\"42\" />\r\n  <w value=\"\xC3\xA9t\xC3\xA9\" />\r\n</r>\r\n");
  VI_CHECK(d->bytes() == expected);
  VI_CHECK(static_cast<unsigned char>(d->bytes()[0]) == 0xFF && static_cast<unsigned char>(d->bytes()[1]) == 0xFE);
  // Non-ASCII replacement in UTF-16.
  VI_REQUIRE(d->set(*xml::parse_locator("v"), "\xE2\x82\xAC").has_value());  // U+20AC
  VI_CHECK(*d->get(*xml::parse_locator("v")) == "\xE2\x82\xAC");
}

VI_TEST(xml_doctype_and_entity_refused) {
  VI_CHECK(!xml::Document::parse("<!DOCTYPE r [<!ENTITY x \"boom\">]><r><v value=\"&x;\"/></r>").has_value());
  VI_CHECK(!xml::Document::parse("<?xml version=\"1.0\"?><!DOCTYPE r SYSTEM \"r.dtd\"><r/>").has_value());
  VI_CHECK(!xml::Document::parse("<r><!ENTITY x \"y\"><v value=\"1\"/></r>").has_value());
  // An undeclared (non-predefined) entity in a value is refused too.
  VI_CHECK(!xml::Document::parse("<r><v value=\"&x;\"/></r>").has_value());
  // UTF-16BE is not supported.
  VI_CHECK(!xml::Document::parse(std::string("\xFE\xFF\x00<\x00r\x00/\x00>", 10)).has_value());
}

VI_TEST(xml_malformed_refused) {
  VI_CHECK(!xml::Document::parse("<r><v value=\"1\"></r>").has_value());        // v never closed
  VI_CHECK(!xml::Document::parse("<r><v value=1 /></r>").has_value());          // unquoted
  VI_CHECK(!xml::Document::parse("<r><v value=\"1\" value=\"2\"/></r>").has_value());  // duplicate attribute
  VI_CHECK(!xml::Document::parse("<r><!-- no end </r>").has_value());
  VI_CHECK(!xml::Document::parse("just text").has_value());
  VI_CHECK(!xml::Document::parse("<r></s>").has_value());
}

VI_TEST(xml_locators) {
  auto l = xml::parse_locator("Name[3]@attr");
  VI_REQUIRE(l.has_value());
  VI_CHECK(l->local_name == "Name");
  VI_CHECK_EQ(l->occurrence, 3u);
  VI_CHECK(l->attribute == "attr");
  VI_CHECK(xml::format_locator(*l) == "Name[3]@attr");
  VI_CHECK(xml::format_locator(*xml::parse_locator("Name")) == "Name");
  VI_CHECK(!xml::parse_locator("Name[0]").has_value());
  VI_CHECK(!xml::parse_locator("Name[x]").has_value());
  VI_CHECK(!xml::parse_locator("").has_value());
  auto d = xml::Document::parse(kDoc);
  VI_REQUIRE(d.has_value());
  VI_CHECK(!d->get(*xml::parse_locator("Quality[3]")).has_value());
  VI_CHECK(!d->set(*xml::parse_locator("Missing"), "1").has_value());
  VI_CHECK(d->bytes() == kDoc);
}

VI_TEST(xml_diff_reports_changes) {
  auto a = xml::Document::parse(kDoc);
  auto b = xml::Document::parse(kDoc);
  VI_REQUIRE(a && b);
  VI_REQUIRE(b->set(*xml::parse_locator("Quality[2]"), "9").has_value());
  const auto changes = xml::diff(*a, *b);
  VI_REQUIRE(changes.size() == 1u);
  VI_CHECK(changes[0].local_name == "Quality");
  VI_CHECK_EQ(changes[0].occurrence, 2u);
  VI_CHECK(changes[0].attribute == "value");
  VI_CHECK(*changes[0].old_value == "3");
  VI_CHECK(*changes[0].new_value == "9");
}
