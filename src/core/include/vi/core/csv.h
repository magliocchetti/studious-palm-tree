#pragma once
// CSV writer/reader (RFC 4180 quoting; https://www.rfc-editor.org/rfc/rfc4180). Written for this project.
//
// Writer: fixed header, every row must have exactly header.size() cells (std::logic_error otherwise, a
// programming error). Doubles use std::to_chars shortest round-trip text, so a value re-reads bit-exactly;
// NaN is written as NA, infinities as Inf / -Inf. A field is quoted when it contains ',', '"', CR or LF,
// with embedded quotes doubled. In a 1-column file an empty field is written as "" so its record is not
// mistaken for a blank line (which the reader skips).
//
//   vi::csv::Writer w({"frame", "ms"});
//   w.row(1, 16.6667);           // or w.add(1).add(16.6667).end_row();
//   vi::fs::atomic_write(path, w.str());
//
// Reader: quoted fields (including embedded separators, doubled quotes and line breaks), CRLF / LF / CR
// line ends, a leading UTF-8 BOM is skipped (PresentMon writes one), completely empty lines are skipped.
// The first record is the header; every following record is passed to the callback with a
// name -> column index map. Strict RFC 4180: a quote inside an unquoted field, text after a closing quote
// and an unterminated quoted field are errors; so is a record whose field count differs from the header
// (unless ReadOptions::strict_column_count is false).
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace vi::csv {

// Shortest round-trip text of a double; NaN -> "NA", +inf -> "Inf", -inf -> "-Inf".
std::string format_double(double v);
// RFC 4180 quoting of one field (returned unchanged when no quoting is needed).
std::string quote_field(std::string_view s);

class Writer {
 public:
  explicit Writer(std::vector<std::string> header, std::string_view line_end = "\n");

  Writer& add(std::string_view text);
  Writer& add(const char* text) { return add(std::string_view(text)); }
  Writer& add(const std::string& text) { return add(std::string_view(text)); }
  Writer& add(double v);
  Writer& add(float v) { return add(static_cast<double>(v)); }
  Writer& add(bool v) { return add(std::string_view(v ? "true" : "false")); }
  template <std::integral I>
  Writer& add(I v) {
    if constexpr (std::is_signed_v<I>) return add_int(static_cast<int64_t>(v));
    else return add_uint(static_cast<uint64_t>(v));
  }
  // Completes the current row; throws std::logic_error when the cell count differs from the header.
  void end_row();
  template <class... T>
  void row(const T&... cells) {
    (add(cells), ...);
    end_row();
  }

  size_t columns() const { return columns_; }
  size_t rows() const { return rows_; }
  const std::string& str() const { return out_; }  // header + completed rows

 private:
  Writer& add_int(int64_t v);
  Writer& add_uint(uint64_t v);
  Writer& cell(std::string_view already_quoted);

  std::string out_;
  std::string line_end_;
  size_t columns_ = 0;
  size_t rows_ = 0;
  size_t cells_in_row_ = 0;
};

class Header {
 public:
  Header() = default;
  explicit Header(std::vector<std::string> names);
  const std::vector<std::string>& names() const { return names_; }
  size_t size() const { return names_.size(); }
  // Index of the FIRST column with this exact name.
  std::optional<size_t> index(std::string_view name) const;

 private:
  std::vector<std::string> names_;
  std::unordered_map<std::string, size_t> index_;
};

struct Row {
  const Header& header;
  std::span<const std::string> fields;
  size_t line = 0;  // 1-based physical line where the record starts
  // Field of the named column, or nullopt when the column does not exist (or the row is short).
  std::optional<std::string_view> get(std::string_view column) const;
};

struct ReadOptions {
  bool strict_column_count = true;
};

struct ReadError {
  std::string message;
  size_t line = 0;    // 1-based
  size_t offset = 0;  // byte offset into the input
};

// Return false from the callback to stop early (not an error).
using RowCallback = std::function<bool(const Row&)>;

// Parses `text`; calls on_row for every data record. Returns the number of data records delivered.
std::expected<size_t, ReadError> read(std::string_view text, const RowCallback& on_row, const ReadOptions& options = {});

// Header only (first record), e.g. to validate the columns of a file before streaming it.
std::expected<Header, ReadError> read_header(std::string_view text);

}  // namespace vi::csv
