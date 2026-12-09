// vi::json::parse (strict RFC 8259), typed accessors, clone() vs shallow copy, dump options.
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "vi/core/json.h"
#include "vi/core/json_read.h"
#include "vi/core/test.h"

using vi::json::DumpOptions;
using vi::json::ParseOptions;
using vi::json::Value;

namespace {

Value must_parse(std::string_view text, const ParseOptions& opt = {}) {
  auto r = vi::json::parse(text, opt);
  if (!r) {
    ::vi::test::report_failure(__FILE__, __LINE__,
                               "parse failed: " + vi::json::to_string(r.error()) + " for: " + std::string(text));
    throw ::vi::test::Failure{};
  }
  return *r;
}

// Parses `text`, expects failure at exactly `offset`.
void expect_error_at(std::string_view text, size_t offset, const ParseOptions& opt = {}) {
  auto r = vi::json::parse(text, opt);
  if (r) {
    ::vi::test::report_failure(__FILE__, __LINE__, "expected a parse error for: " + std::string(text));
    return;
  }
  if (r.error().offset != offset)
    ::vi::test::report_failure(__FILE__, __LINE__,
                               "wrong error offset for <" + std::string(text) + ">: got " +
                                   std::to_string(r.error().offset) + " (" + r.error().message + "), expected " +
                                   std::to_string(offset));
}

template <class T>
bool holds(const Value& v) {
  return std::holds_alternative<T>(v.storage());
}

std::string nested_arrays(size_t depth) { return std::string(depth, '[') + std::string(depth, ']'); }

}  // namespace

// 30 fixtures covering every value kind, the integer range edges, escapes, non-ASCII text, nesting and
// whitespace. Each one must survive parse -> dump -> parse unchanged, in compact and indented form.
VI_TEST(json_read_fixtures_round_trip) {
  const std::vector<std::string> fixtures = {
      "null",
      "true",
      "false",
      "0",
      "-0",
      "-9223372036854775808",
      "9223372036854775807",
      "18446744073709551615",
      "18446744073709551616",
      "3.14159",
      "-1.5e-300",
      "1E+2",
      "0.1",
      R"("")",
      R"("hello")",
      R"("esc \" \\ \/ \b \f \n \r \t")",
      R"("\u0000\u001f")",
      R"("\u00e9\u4e2d\ud83d\ude00")",
      "\"\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80\"",  // the same three code points as raw UTF-8
      "[]",
      "{}",
      "[1,2,3]",
      "[[[]],[{}]]",
      R"({"a":1,"b":[true,false,null],"c":{"d":"e"}})",
      " \t\r\n{ \"spaced\" : [ 1 , 2 ] } \n",
      R"({"k":-0.0})",
      "[1e308,-1e-307,2.2250738585072014e-308]",
      R"({"nested":{"deep":{"deeper":[{"x":1.25}]}}})",
      R"({"z":1,"a":2,"m":3})",
      "[0,-1,1,123456789012,-123456789012,0.5,-0.25,1.0e10]",
  };
  VI_CHECK_EQ(fixtures.size(), size_t{30});
  for (const std::string& f : fixtures) {
    const Value v1 = must_parse(f);
    for (int indent : {0, 2}) {
      DumpOptions opt;
      opt.indent = indent;
      opt.round_trip_doubles = true;
      const std::string t1 = v1.dump(opt);
      const Value v2 = must_parse(t1);
      if (!(v1 == v2)) ::vi::test::report_failure(__FILE__, __LINE__, "round trip changed the value of: " + f);
      VI_CHECK_EQ(v2.dump(opt), t1);  // dumping is a fixed point after one round trip
    }
  }
  // Key order is preserved.
  VI_CHECK_EQ(must_parse(R"({"z":1,"a":2,"m":3})").dump(0), std::string(R"({"z":1,"a":2,"m":3})"));
  // The surrogate-pair escape and the raw UTF-8 spelling decode to identical bytes.
  VI_CHECK(must_parse(fixtures[17]) == must_parse(fixtures[18]));
  const Value ctl = must_parse(fixtures[16]);  // named: as_string() points into the Value
  VI_REQUIRE(ctl.as_string() != nullptr);
  VI_CHECK_EQ(*ctl.as_string(), std::string("\0\x1f", 2));
}

VI_TEST(json_read_number_kinds) {
  const Value max_i = must_parse("9223372036854775807");
  VI_CHECK(holds<int64_t>(max_i));
  VI_CHECK(max_i.as_int64() == std::numeric_limits<int64_t>::max());
  const Value min_i = must_parse("-9223372036854775808");
  VI_CHECK(min_i.as_int64() == std::numeric_limits<int64_t>::min());
  VI_CHECK(!min_i.as_uint64());

  // Above INT64_MAX: uint64.
  const Value above = must_parse("9223372036854775808");
  VI_CHECK(holds<uint64_t>(above));
  VI_CHECK(above.as_uint64() == uint64_t{9223372036854775808ULL});
  VI_CHECK(!above.as_int64());
  VI_CHECK(above.as_double().has_value());
  const Value max_u = must_parse("18446744073709551615");
  VI_CHECK(max_u.as_uint64() == std::numeric_limits<uint64_t>::max());

  // Beyond 64 bits, or any fraction/exponent: double.
  VI_CHECK(holds<double>(must_parse("18446744073709551616")));
  VI_CHECK(holds<double>(must_parse("-9223372036854775809")));
  VI_CHECK(holds<double>(must_parse("1.0")));
  VI_CHECK(holds<double>(must_parse("1e0")));
  VI_CHECK(must_parse("1E+2").as_double() == 100.0);
  VI_CHECK(!must_parse("1.5").as_int64());  // doubles are never narrowed
  VI_CHECK(must_parse("7").as_double() == 7.0);
}

VI_TEST(json_read_invalid_inputs_report_exact_offsets) {
  expect_error_at("", 0);
  expect_error_at("   ", 3);
  expect_error_at("[1,]", 3);
  expect_error_at("[1 2]", 3);
  expect_error_at(R"({"a" 1})", 5);
  expect_error_at(R"({"a":1,})", 7);
  expect_error_at("{a:1}", 1);
  expect_error_at("tru", 3);
  expect_error_at("trux", 3);
  expect_error_at("nul1", 3);
  expect_error_at("01", 1);
  expect_error_at("-", 1);
  expect_error_at("-a", 1);
  expect_error_at("1.", 2);
  expect_error_at("1.e5", 2);
  expect_error_at("1e", 2);
  expect_error_at("1e+", 3);
  expect_error_at(".5", 0);
  expect_error_at("+1", 0);
  expect_error_at("NaN", 0);
  expect_error_at("1e400", 0);       // overflows double
  expect_error_at("\"abc", 4);       // unterminated string
  expect_error_at("\"a\x01\"", 2);   // raw control character
  expect_error_at(R"("\x")", 1);     // invalid escape: offset of the backslash
  expect_error_at(R"("\u12G4")", 5); // offset of the bad hex digit
  expect_error_at(R"("\ud800")", 1);         // unpaired high surrogate
  expect_error_at(R"("\udc00")", 1);         // unpaired low surrogate
  expect_error_at(R"("\ud800\u0041")", 1);  // high surrogate followed by a non-low-surrogate escape
  expect_error_at("\"\xC0\xAF\"", 1);        // overlong lead byte
  expect_error_at("\"\xE2\x28\xA1\"", 2);    // bad continuation byte
  expect_error_at("\"\xED\xA0\x80\"", 2);    // UTF-8-encoded surrogate
  expect_error_at("\"\xF4\x90\x80\x80\"", 2);// above U+10FFFF
  expect_error_at("[1]x", 3);
  expect_error_at(R"(["a",])", 5);
  expect_error_at("\xEF\xBB\xBF{}", 0);      // BOM rejected by default
  ParseOptions bom;
  bom.allow_bom = true;
  VI_CHECK(vi::json::parse("\xEF\xBB\xBF{}", bom).has_value());
  ParseOptions small;
  small.max_bytes = 2;
  expect_error_at("[1]", 2, small);
  // Messages are human readable.
  const auto r = vi::json::parse("[1,]");
  VI_REQUIRE(!r);
  VI_CHECK(vi::json::to_string(r.error()).find("at byte 3") != std::string::npos);
}

VI_TEST(json_read_depth_limit) {
  VI_CHECK(vi::json::parse(nested_arrays(64)).has_value());
  expect_error_at(nested_arrays(65), 64);  // the 65th '[' is the offending byte
  std::string obj;
  for (int i = 0; i < 65; ++i) obj += R"({"a":)";
  obj += "1";
  obj += std::string(65, '}');
  expect_error_at(obj, 64 * 5);
  ParseOptions deep;
  deep.max_depth = 100;
  VI_CHECK(vi::json::parse(nested_arrays(100), deep).has_value());
  // Any larger request is clamped to the parser's hard limit (256), which keeps the recursion inside the
  // default 1 MiB stack even in unoptimized builds.
  ParseOptions unlimited;
  unlimited.max_depth = static_cast<size_t>(-1);
  VI_CHECK(vi::json::parse(nested_arrays(256), unlimited).has_value());
  expect_error_at(nested_arrays(257), 256, unlimited);
  std::string objs;
  for (int i = 0; i < 256; ++i) objs += R"({"a":)";
  objs += "1" + std::string(256, '}');
  VI_CHECK(vi::json::parse(objs, unlimited).has_value());
}

VI_TEST(json_read_duplicate_keys) {
  expect_error_at(R"({"a":1,"a":2})", 7);
  // Large objects use a hash index: the duplicate must still be found.
  std::string big = "{";
  for (int i = 0; i < 40; ++i) big += "\"k" + std::to_string(i) + "\":" + std::to_string(i) + ",";
  const size_t dup_at = big.size();
  big += "\"k17\":0}";
  expect_error_at(big, dup_at);
  ParseOptions lax;
  lax.reject_duplicate_keys = false;
  const Value v = must_parse(R"({"a":1,"b":2,"a":3})", lax);
  VI_REQUIRE(v.as_object() != nullptr);
  VI_CHECK_EQ(v.as_object()->size(), size_t{2});
  VI_CHECK(v.find("a")->as_int64() == 3);              // last value wins...
  VI_CHECK_EQ(v.as_object()->front().first, std::string("a"));  // ...at the first position
}

VI_TEST(json_typed_accessors) {
  const Value v = must_parse(R"({"b":true,"i":-3,"u":18446744073709551615,"d":2.5,"s":"x","a":[1],"o":{},"n":null})");
  VI_CHECK(v.find("b")->as_bool() == true);
  VI_CHECK(!v.find("i")->as_bool());
  VI_CHECK(v.find("i")->as_int64() == -3);
  VI_CHECK(!v.find("i")->as_uint64());
  VI_CHECK(v.find("u")->as_uint64() == std::numeric_limits<uint64_t>::max());
  VI_CHECK(v.find("d")->as_double() == 2.5);
  VI_CHECK(v.find("s")->as_string() && *v.find("s")->as_string() == "x");
  VI_CHECK(v.find("s")->as_array() == nullptr);
  VI_CHECK(v.find("a")->as_array() && v.find("a")->as_array()->size() == 1);
  VI_CHECK(v.find("o")->as_object() && v.find("o")->as_object()->empty());
  VI_CHECK(v.find("n")->is_null());
  VI_CHECK(v.find("d")->is_number() && v.find("u")->is_number() && !v.find("s")->is_number());
  VI_CHECK(v.find("a")->as_object() == nullptr);
}

// Documents the CURRENT semantics: a plain copy shares arrays/objects (json.h:22-23 shared_ptr storage, and
// operator[] mutates in place), clone() does not.
VI_TEST(json_clone_vs_aliasing_copy) {
  Value a = must_parse(R"({"k":1,"arr":[1,2],"obj":{"x":"y"}})");
  Value b = a;  // shallow: shares the object
  b["k"] = 2;
  VI_CHECK(a.find("k")->as_int64() == 2);  // the original changed too

  Value c = a.clone();  // deep
  c["k"] = 3;
  c["arr"].push(9);
  c["obj"]["x"] = "z";
  c["new"] = true;
  VI_CHECK(a.find("k")->as_int64() == 2);
  VI_CHECK_EQ(a.find("arr")->as_array()->size(), size_t{2});
  VI_CHECK_EQ(*a.find("obj")->find("x")->as_string(), std::string("y"));
  VI_CHECK(a.find("new") == nullptr);
  VI_CHECK(c.find("k")->as_int64() == 3);
  VI_CHECK_EQ(c.find("arr")->as_array()->size(), size_t{3});

  // A fresh clone compares equal; mutable_array edits only the clone.
  Value d = a.clone();
  VI_CHECK(d == a);
  (*d["arr"].mutable_array())[0] = "edited";
  VI_CHECK(!(d == a));
  VI_CHECK(a.find("arr")->as_array()->at(0).as_int64() == 1);
}

VI_TEST(json_equality_semantics) {
  VI_CHECK(must_parse("5") == Value(uint64_t{5}));
  VI_CHECK(!(must_parse("1") == must_parse("1.0")));  // integer vs double are different kinds
  VI_CHECK(!(must_parse(R"({"a":1,"b":2})") == must_parse(R"({"b":2,"a":1})")));  // member order matters
  VI_CHECK(!(must_parse("-1") == Value(std::numeric_limits<uint64_t>::max())));
}

VI_TEST(json_dump_options) {
  Value v;
  v["b"] = 0.1;
  v["a"] = 3.0;
  v["c"] = 123456789.123;
  // Phase 0 default format (%.6g) is unchanged.
  VI_CHECK_EQ(v.dump(0), std::string(R"({"b":0.1,"a":3,"c":1.23457e+08})"));
  DumpOptions exact;
  exact.indent = 0;
  exact.round_trip_doubles = true;
  VI_CHECK_EQ(v.dump(exact), std::string(R"({"b":0.1,"a":3.0,"c":123456789.123})"));
  exact.sort_keys = true;
  VI_CHECK_EQ(v.dump(exact), std::string(R"({"a":3.0,"b":0.1,"c":123456789.123})"));
  VI_CHECK_EQ(vi::json::format_double_round_trip(1e300), std::string("1e+300"));
  VI_CHECK_EQ(vi::json::format_double_round_trip(-0.0), std::string("-0.0"));
  VI_CHECK_EQ(vi::json::format_double_round_trip(std::numeric_limits<double>::quiet_NaN()), std::string("null"));
}
