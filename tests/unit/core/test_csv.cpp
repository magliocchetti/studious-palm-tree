// vi::csv writer/reader: RFC 4180 quoting round trip, shortest round-trip doubles, a BOM'd PresentMon-style
// fixture, and the strictness rules of the reader.
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "vi/core/csv.h"
#include "vi/core/test.h"

namespace {

struct Collected {
  std::vector<std::vector<std::string>> rows;
  std::vector<size_t> lines;
};

Collected read_all(std::string_view text, const vi::csv::ReadOptions& opt = {}) {
  Collected c;
  auto r = vi::csv::read(
      text,
      [&](const vi::csv::Row& row) {
        c.rows.emplace_back(row.fields.begin(), row.fields.end());
        c.lines.push_back(row.line);
        return true;
      },
      opt);
  if (!r) {
    ::vi::test::report_failure(__FILE__, __LINE__, "csv read failed: " + r.error().message);
    throw ::vi::test::Failure{};
  }
  VI_CHECK_EQ(*r, c.rows.size());
  return c;
}

double parse_double(const std::string& s) {
  double d = 0;
  const auto r = std::from_chars(s.data(), s.data() + s.size(), d);
  VI_CHECK(r.ec == std::errc{} && r.ptr == s.data() + s.size());
  return d;
}

}  // namespace

VI_TEST(csv_quoting_round_trip) {
  const std::vector<std::string> tricky = {
      "plain", "with,comma", "with \"quotes\"", "line\nbreak", "crlf\r\nbreak", "", " spaced ", "\"", ",", "a,\"b\"\nc",
  };
  for (const char* eol : {"\n", "\r\n"}) {
    vi::csv::Writer w({"id", "text", "x"}, eol);
    for (size_t i = 0; i < tricky.size(); ++i) w.row(i, tricky[i], -static_cast<int64_t>(i));
    VI_CHECK_EQ(w.rows(), tricky.size());
    const Collected c = read_all(w.str());
    VI_REQUIRE(c.rows.size() == tricky.size());
    for (size_t i = 0; i < tricky.size(); ++i) {
      VI_CHECK_EQ(c.rows[i].size(), size_t{3});
      VI_CHECK_EQ(c.rows[i][0], std::to_string(i));
      VI_CHECK_EQ(c.rows[i][1], tricky[i]);
      VI_CHECK_EQ(c.rows[i][2], i == 0 ? std::string("0") : "-" + std::to_string(i));
    }
  }
  VI_CHECK_EQ(vi::csv::quote_field("a\"b"), std::string("\"a\"\"b\""));
  VI_CHECK_EQ(vi::csv::quote_field("ab"), std::string("ab"));
  // Header names are quoted by the same rule.
  vi::csv::Writer h({"a,b", "c"});
  VI_CHECK_EQ(h.str(), std::string("\"a,b\",c\n"));
}

VI_TEST(csv_doubles_shortest_round_trip) {
  const std::vector<double> values = {0.1, 1.0 / 3.0, 16.666666666666668, 1e-300, 123456789.123, -0.0, 5.0,
                                      std::numeric_limits<double>::max(), std::numeric_limits<double>::denorm_min()};
  vi::csv::Writer w({"v"});
  for (double v : values) w.row(v);
  const Collected c = read_all(w.str());
  VI_REQUIRE(c.rows.size() == values.size());
  for (size_t i = 0; i < values.size(); ++i)
    VI_CHECK_EQ(std::bit_cast<uint64_t>(parse_double(c.rows[i][0])), std::bit_cast<uint64_t>(values[i]));
  VI_CHECK_EQ(vi::csv::format_double(0.1), std::string("0.1"));
  VI_CHECK_EQ(vi::csv::format_double(std::numeric_limits<double>::quiet_NaN()), std::string("NA"));
  VI_CHECK_EQ(vi::csv::format_double(std::numeric_limits<double>::infinity()), std::string("Inf"));
  VI_CHECK_EQ(vi::csv::format_double(-std::numeric_limits<double>::infinity()), std::string("-Inf"));
  vi::csv::Writer nan_w({"a", "b"});
  nan_w.row(std::numeric_limits<double>::quiet_NaN(), true);
  VI_CHECK_EQ(nan_w.str(), std::string("a,b\nNA,true\n"));
}

// An empty field in a 1-column file must not turn into a blank line (the reader skips blank lines, so the
// record would vanish); the same holds for an empty single header name.
VI_TEST(csv_single_column_empty_field_round_trip) {
  vi::csv::Writer w({"name"});
  w.row("a");
  w.row("");
  w.row("b");
  VI_CHECK_EQ(w.str(), std::string("name\na\n\"\"\nb\n"));
  const Collected c = read_all(w.str());
  VI_REQUIRE(c.rows.size() == 3);
  VI_CHECK(c.rows[1] == (std::vector<std::string>{""}));
  VI_CHECK(c.lines == (std::vector<size_t>{2, 3, 4}));

  vi::csv::Writer e({""});
  e.row(7);
  auto header = vi::csv::read_header(e.str());
  VI_REQUIRE(header.has_value());
  VI_REQUIRE(header->size() == 1);
  VI_CHECK_EQ(header->names()[0], std::string());
  const Collected d = read_all(e.str());
  VI_REQUIRE(d.rows.size() == 1);
  VI_CHECK_EQ(d.rows[0][0], std::string("7"));

  // Multi-column rows keep the unquoted empty field.
  vi::csv::Writer m({"a", "b"});
  m.row("", "");
  VI_CHECK_EQ(m.str(), std::string("a,b\n,\n"));
}

VI_TEST(csv_writer_column_count_is_enforced) {
  vi::csv::Writer w({"a", "b"});
  bool threw = false;
  try {
    w.add(1).end_row();  // one cell short
  } catch (const std::logic_error&) {
    threw = true;
  }
  VI_CHECK(threw);
  threw = false;
  vi::csv::Writer w2({"a"});
  try {
    w2.add(1).add(2);  // one cell too many
  } catch (const std::logic_error&) {
    threw = true;
  }
  VI_CHECK(threw);
  threw = false;
  try {
    vi::csv::Writer empty({});
  } catch (const std::logic_error&) {
    threw = true;
  }
  VI_CHECK(threw);
}

// Synthetic fixture in the shape PresentMon writes (UTF-8 BOM, CRLF, header + 2 records). Column names are
// PresentMon CSV columns (PresentMon/CsvOutput.cpp); values are made up.
VI_TEST(csv_presentmon_style_bom_fixture) {
  const std::string fixture =
      "\xEF\xBB\xBF"
      "Application,ProcessID,MsBetweenPresents,MsBetweenAppStart,MsGPUBusy,FrameType\r\n"
      "game.exe,1234,16.6667,16.6612,9.25,Application\r\n"
      "\"stand in, demo.exe\",1234,33.3334,33.3301,NA,\"Application\"\r\n";
  auto header = vi::csv::read_header(fixture);
  VI_REQUIRE(header.has_value());
  VI_CHECK_EQ(header->size(), size_t{6});
  VI_CHECK_EQ(header->names()[0], std::string("Application"));  // BOM stripped
  VI_CHECK(header->index("MsBetweenPresents") == size_t{2});
  VI_CHECK(!header->index("NoSuchColumn"));

  std::vector<std::string> apps, between;
  std::vector<size_t> lines;
  auto n = vi::csv::read(fixture, [&](const vi::csv::Row& row) {
    apps.emplace_back(*row.get("Application"));
    between.emplace_back(*row.get("MsBetweenPresents"));
    lines.push_back(row.line);
    VI_CHECK(!row.get("NoSuchColumn"));
    return true;
  });
  VI_REQUIRE(n.has_value());
  VI_CHECK_EQ(*n, size_t{2});
  VI_REQUIRE(apps.size() == 2);
  VI_CHECK_EQ(apps[0], std::string("game.exe"));
  VI_CHECK_EQ(apps[1], std::string("stand in, demo.exe"));
  VI_CHECK_EQ(between[1], std::string("33.3334"));
  VI_CHECK(lines == (std::vector<size_t>{2, 3}));
}

VI_TEST(csv_reader_line_ends_and_blank_lines) {
  const Collected lf = read_all("a,b\n1,2\n\n3,4");  // blank line skipped, no final newline
  VI_REQUIRE(lf.rows.size() == 2);
  VI_CHECK(lf.rows[1] == (std::vector<std::string>{"3", "4"}));
  VI_CHECK(lf.lines == (std::vector<size_t>{2, 4}));
  const Collected cr = read_all("a,b\r1,2\r3,4\r");  // lone CR line ends
  VI_CHECK_EQ(cr.rows.size(), size_t{2});
  const Collected multi = read_all("a,b\n\"x\ny\",2\n5,6\n");  // a quoted line break spans physical lines
  VI_REQUIRE(multi.rows.size() == 2);
  VI_CHECK_EQ(multi.rows[0][0], std::string("x\ny"));
  VI_CHECK(multi.lines == (std::vector<size_t>{2, 4}));
  const Collected trailing = read_all("a,b\n1,\n");  // trailing separator = empty last field
  VI_REQUIRE(trailing.rows.size() == 1);
  VI_CHECK(trailing.rows[0] == (std::vector<std::string>{"1", ""}));
  // Early stop is not an error.
  size_t seen = 0;
  auto r = vi::csv::read("a\n1\n2\n3\n", [&](const vi::csv::Row&) { return ++seen < 2; });
  VI_CHECK(r.has_value() && *r == 2 && seen == 2);
}

VI_TEST(csv_reader_strictness) {
  const auto error_of = [](std::string_view text, const vi::csv::ReadOptions& opt = {}) {
    auto r = vi::csv::read(text, nullptr, opt);
    return r ? vi::csv::ReadError{} : r.error();
  };
  auto e = error_of("a,b\n\"unterminated,1\n");
  VI_CHECK(e.message.find("unterminated") != std::string::npos);
  VI_CHECK_EQ(e.offset, size_t{4});
  VI_CHECK_EQ(e.line, size_t{2});
  e = error_of("a,b\nx\"y,1\n");
  VI_CHECK(e.message.find("quote inside") != std::string::npos);
  VI_CHECK_EQ(e.offset, size_t{5});
  e = error_of("a,b\n\"x\"y,1\n");
  VI_CHECK(e.message.find("after a closing quote") != std::string::npos);
  VI_CHECK_EQ(e.offset, size_t{7});
  e = error_of("a,b\n1,2,3\n");
  VI_CHECK(e.message.find("3 fields") != std::string::npos);
  VI_CHECK_EQ(e.line, size_t{2});
  VI_CHECK_EQ(e.offset, size_t{4});
  vi::csv::ReadOptions lax;
  lax.strict_column_count = false;
  VI_CHECK(error_of("a,b\n1,2,3\n", lax).message.empty());
  VI_CHECK(!vi::csv::read("", nullptr).has_value());  // no header
}
