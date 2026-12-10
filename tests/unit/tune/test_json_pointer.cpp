// JSON pointer (RFC 6901) editor for the json_pointer settings format. Correctness only.
#include <string>

#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/tune/json_pointer.h"

using namespace vi;
using namespace vi::tune;

namespace {
json::Value parse(std::string_view t) {
  auto v = json::parse(t);
  if (!v) throw std::runtime_error("test JSON does not parse");
  return std::move(*v);
}
}  // namespace

VI_TEST(jptr_edit_on_clone_never_changes_source) {
  const json::Value src = parse(R"({"a": 1, "b": {"c": [1, 2, 3]}, "d": "x"})");
  const std::string before = src.dump(0);
  auto edited = jptr::set(src, "/b/c/1", json::Value(42));
  VI_REQUIRE(edited.has_value());
  VI_CHECK(src.dump(0) == before);  // the source document is untouched (no shared containers)
  VI_CHECK(edited->dump(0) == R"({"a":1,"b":{"c":[1,42,3]},"d":"x"})");
  // Editing the result afterwards does not reach the source either.
  (*edited)["a"] = 7;
  VI_CHECK(src.dump(0) == before);
  // A value taken from the source and set elsewhere is copied, not aliased.
  auto e2 = jptr::set(src, "/d", *jptr::resolve(src, "/b"));
  VI_REQUIRE(e2.has_value());
  (*e2)["d"]["c"].push(9);
  VI_CHECK(src.dump(0) == before);
}

VI_TEST(jptr_rfc6901_section5_examples) {
  // RFC 6901 section 5 (https://www.rfc-editor.org/rfc/rfc6901#section-5).
  const json::Value doc = parse(R"({"foo": ["bar", "baz"], "": 0, "a/b": 1, "c%d": 2, "e^f": 3, "g|h": 4,
                                    "i\\j": 5, "k\"l": 6, " ": 7, "m~n": 8})");
  VI_CHECK(jptr::resolve(doc, "") == &doc);
  VI_CHECK(jptr::resolve(doc, "/foo")->dump(0) == R"(["bar","baz"])");
  VI_CHECK(*jptr::resolve(doc, "/foo/0")->as_string() == "bar");
  VI_CHECK_EQ(*jptr::resolve(doc, "/")->as_int64(), 0);
  VI_CHECK_EQ(*jptr::resolve(doc, "/a~1b")->as_int64(), 1);
  VI_CHECK_EQ(*jptr::resolve(doc, "/c%d")->as_int64(), 2);
  VI_CHECK_EQ(*jptr::resolve(doc, "/e^f")->as_int64(), 3);
  VI_CHECK_EQ(*jptr::resolve(doc, "/g|h")->as_int64(), 4);
  VI_CHECK_EQ(*jptr::resolve(doc, "/i\\j")->as_int64(), 5);
  VI_CHECK_EQ(*jptr::resolve(doc, "/k\"l")->as_int64(), 6);
  VI_CHECK_EQ(*jptr::resolve(doc, "/ ")->as_int64(), 7);
  VI_CHECK_EQ(*jptr::resolve(doc, "/m~0n")->as_int64(), 8);
  // Decoding order: "~01" is "~1" (not "/").
  const json::Value d2 = parse(R"({"~1": 10, "/": 11})");
  VI_CHECK_EQ(*jptr::resolve(d2, "/~01")->as_int64(), 10);
  VI_CHECK_EQ(*jptr::resolve(d2, "/~1")->as_int64(), 11);
  VI_CHECK(jptr::format({"a/b", "m~n"}) == "/a~1b/m~0n");
}

VI_TEST(jptr_errors_and_missing) {
  const json::Value doc = parse(R"({"a": [1, 2], "s": "x"})");
  VI_CHECK(!jptr::parse("a").has_value());     // no leading '/'
  VI_CHECK(!jptr::parse("/a~2").has_value());  // invalid escape
  VI_CHECK(!jptr::parse("/a~").has_value());
  VI_CHECK(jptr::resolve(doc, "/missing") == nullptr);
  VI_CHECK(jptr::resolve(doc, "/a/2") == nullptr);
  VI_CHECK(jptr::resolve(doc, "/a/01") == nullptr);  // leading zero is not an index (RFC 6901 section 4)
  VI_CHECK(jptr::resolve(doc, "/a/-") == nullptr);
  VI_CHECK(jptr::resolve(doc, "/s/x") == nullptr);
  VI_CHECK(!jptr::set(doc, "/missing/x", json::Value(1)).has_value());  // parent must exist
  VI_CHECK(!jptr::set(doc, "/a/5", json::Value(1)).has_value());
  VI_CHECK(!jptr::set(doc, "/s/x", json::Value(1)).has_value());
  auto app = jptr::set(doc, "/a/-", json::Value(3));
  VI_REQUIRE(app.has_value());
  VI_CHECK(app->dump(0) == R"({"a":[1,2,3],"s":"x"})");
}

VI_TEST(jptr_edit_text_keeps_order_and_bom) {
  const std::string text = "\xEF\xBB\xBF{\n  \"z\": 1,\n  \"render_scale\": 1.0,\n  \"a\": \"on\"\n}\n";
  auto out = jptr::edit_text(text, {{"/render_scale", json::Value(0.5)}, {"/new_key", json::Value(3)}});
  VI_REQUIRE(out.has_value());
  VI_CHECK(*out == "\xEF\xBB\xBF{\n  \"z\": 1,\n  \"render_scale\": 0.5,\n  \"a\": \"on\",\n  \"new_key\": 3\n}\n");
  auto v = jptr::read_value(*out, "/render_scale");
  VI_REQUIRE(v.has_value());
  VI_CHECK(*v->as_double() == 0.5);
  // Duplicate keys are refused (settings must be unambiguous).
  VI_CHECK(!jptr::edit_text(R"({"a": 1, "a": 2})", {{"/a", json::Value(3)}}).has_value());
  VI_CHECK(!jptr::read_value("{", "/a").has_value());
  // Round-trip doubles survive bit-exactly.
  auto r = jptr::edit_text("{}", {{"/x", json::Value(0.1)}});
  VI_REQUIRE(r.has_value());
  VI_CHECK(*jptr::read_value(*r, "/x")->as_double() == 0.1);
}
