#include "vi/core/csv.h"

#include <charconv>
#include <cmath>
#include <stdexcept>

namespace vi::csv {

std::string format_double(double v) {
  if (std::isnan(v)) return "NA";
  if (std::isinf(v)) return v > 0 ? "Inf" : "-Inf";
  char buf[64];
  const auto r = std::to_chars(buf, buf + sizeof buf, v);  // shortest round-trip representation
  return std::string(buf, r.ptr);
}

std::string quote_field(std::string_view s) {
  if (s.find_first_of(",\"\r\n") == std::string_view::npos) return std::string(s);
  std::string out;
  out.reserve(s.size() + 2);
  out += '"';
  for (char c : s) {
    if (c == '"') out += '"';
    out += c;
  }
  out += '"';
  return out;
}

// ---- writer -------------------------------------------------------------------------------------------

namespace {
// In a 1-column file an empty field would be written as an empty line, which the reader (like most CSV
// readers) skips as a blank line: the record would silently disappear. Quote it ("") so it survives.
std::string quote_cell(std::string_view s, size_t columns) {
  if (s.empty() && columns == 1) return "\"\"";
  return quote_field(s);
}
}  // namespace

Writer::Writer(std::vector<std::string> header, std::string_view line_end)
    : line_end_(line_end), columns_(header.size()) {
  if (header.empty()) throw std::logic_error("vi::csv::Writer: empty header");
  if (line_end_ != "\n" && line_end_ != "\r\n") throw std::logic_error("vi::csv::Writer: line end must be LF or CRLF");
  for (size_t i = 0; i < header.size(); ++i) {
    if (i) out_ += ',';
    out_ += quote_cell(header[i], columns_);
  }
  out_ += line_end_;
}

Writer& Writer::cell(std::string_view already_quoted) {
  if (cells_in_row_ == columns_)
    throw std::logic_error("vi::csv::Writer: row " + std::to_string(rows_ + 1) + " has more than " +
                           std::to_string(columns_) + " cells");
  if (cells_in_row_) out_ += ',';
  out_ += already_quoted;
  ++cells_in_row_;
  return *this;
}

Writer& Writer::add(std::string_view text) { return cell(quote_cell(text, columns_)); }
Writer& Writer::add(double v) { return cell(format_double(v)); }

Writer& Writer::add_int(int64_t v) {
  char buf[32];
  const auto r = std::to_chars(buf, buf + sizeof buf, v);
  return cell(std::string_view(buf, static_cast<size_t>(r.ptr - buf)));
}

Writer& Writer::add_uint(uint64_t v) {
  char buf[32];
  const auto r = std::to_chars(buf, buf + sizeof buf, v);
  return cell(std::string_view(buf, static_cast<size_t>(r.ptr - buf)));
}

void Writer::end_row() {
  if (cells_in_row_ != columns_)
    throw std::logic_error("vi::csv::Writer: row " + std::to_string(rows_ + 1) + " has " +
                           std::to_string(cells_in_row_) + " cells, header has " + std::to_string(columns_));
  out_ += line_end_;
  cells_in_row_ = 0;
  ++rows_;
}

// ---- reader -------------------------------------------------------------------------------------------

Header::Header(std::vector<std::string> names) : names_(std::move(names)) {
  for (size_t i = 0; i < names_.size(); ++i) index_.emplace(names_[i], i);  // emplace keeps the first
}

std::optional<size_t> Header::index(std::string_view name) const {
  const auto it = index_.find(std::string(name));
  if (it == index_.end()) return std::nullopt;
  return it->second;
}

std::optional<std::string_view> Row::get(std::string_view column) const {
  const auto i = header.index(column);
  if (!i || *i >= fields.size()) return std::nullopt;
  return std::string_view(fields[*i]);
}

namespace {

class Tokenizer {
 public:
  explicit Tokenizer(std::string_view s) : s_(s) {
    if (s_.size() >= 3 && static_cast<unsigned char>(s_[0]) == 0xEF && static_cast<unsigned char>(s_[1]) == 0xBB &&
        static_cast<unsigned char>(s_[2]) == 0xBF)
      pos_ = 3;
  }

  // Reads the next non-empty record into `fields`. Returns false at end of input (or on error: check err).
  bool next(std::vector<std::string>& fields, size_t& line) {
    fields.clear();
    // Skip completely empty lines.
    while (pos_ < s_.size() && (s_[pos_] == '\n' || s_[pos_] == '\r')) eol();
    if (pos_ >= s_.size()) return false;
    line = line_;
    record_start_ = pos_;
    for (;;) {
      std::string field;
      if (s_[pos_] == '"') {
        const size_t open = pos_;
        const size_t open_line = line_;
        ++pos_;
        for (;;) {
          if (pos_ >= s_.size()) return fail("unterminated quoted field", open_line, open);
          const char c = s_[pos_];
          if (c == '"') {
            if (pos_ + 1 < s_.size() && s_[pos_ + 1] == '"') {
              field += '"';
              pos_ += 2;
              continue;
            }
            ++pos_;
            break;
          }
          if (c == '\n') ++line_;
          if (c == '\r' && !(pos_ + 1 < s_.size() && s_[pos_ + 1] == '\n')) ++line_;
          field += c;
          ++pos_;
        }
        if (pos_ < s_.size() && s_[pos_] != ',' && s_[pos_] != '\n' && s_[pos_] != '\r')
          return fail("unexpected character after a closing quote", line_, pos_);
      } else {
        const size_t start = pos_;
        while (pos_ < s_.size() && s_[pos_] != ',' && s_[pos_] != '\n' && s_[pos_] != '\r') {
          if (s_[pos_] == '"') return fail("quote inside an unquoted field", line_, pos_);
          ++pos_;
        }
        field.assign(s_.substr(start, pos_ - start));
      }
      fields.push_back(std::move(field));
      if (pos_ >= s_.size()) return true;
      if (s_[pos_] == ',') {
        ++pos_;
        if (pos_ >= s_.size()) {  // trailing separator at end of input: one more (empty) field
          fields.emplace_back();
          return true;
        }
        continue;
      }
      eol();  // CR, LF or CRLF ends the record
      return true;
    }
  }

  bool failed() const { return failed_; }
  size_t record_start() const { return record_start_; }
  const ReadError& error() const { return err_; }

 private:
  void eol() {
    if (s_[pos_] == '\r' && pos_ + 1 < s_.size() && s_[pos_ + 1] == '\n') ++pos_;
    ++pos_;
    ++line_;
  }
  bool fail(std::string msg, size_t line, size_t offset) {
    failed_ = true;
    err_ = ReadError{std::move(msg), line, offset};
    return false;
  }

  std::string_view s_;
  size_t pos_ = 0;
  size_t line_ = 1;
  size_t record_start_ = 0;
  bool failed_ = false;
  ReadError err_;
};

// The first record of `t`, as the header.
std::expected<Header, ReadError> next_header(Tokenizer& t) {
  std::vector<std::string> fields;
  size_t line = 0;
  if (!t.next(fields, line)) {
    if (t.failed()) return std::unexpected(t.error());
    return std::unexpected(ReadError{"no header record", 1, 0});
  }
  return Header(std::move(fields));
}

}  // namespace

std::expected<Header, ReadError> read_header(std::string_view text) {
  Tokenizer t(text);
  return next_header(t);
}

std::expected<size_t, ReadError> read(std::string_view text, const RowCallback& on_row, const ReadOptions& options) {
  Tokenizer t(text);
  const auto header = next_header(t);
  if (!header) return std::unexpected(header.error());
  std::vector<std::string> fields;
  size_t line = 0;
  size_t delivered = 0;
  while (t.next(fields, line)) {
    if (options.strict_column_count && fields.size() != header->size())
      return std::unexpected(ReadError{"record has " + std::to_string(fields.size()) + " fields, header has " +
                                           std::to_string(header->size()),
                                       line, t.record_start()});
    ++delivered;
    if (on_row && !on_row(Row{*header, fields, line})) return delivered;
  }
  if (t.failed()) return std::unexpected(t.error());
  return delivered;
}

}  // namespace vi::csv
