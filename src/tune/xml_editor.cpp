// Byte-preserving value-attribute editor (see vi/tune/xml_editor.h). Written for this project.
#include "vi/tune/xml_editor.h"

#include <charconv>
#include <cstring>
#include <map>
#include <tuple>
#include <utility>

#include "vi/core/win.h"

namespace vi::tune::xml {

const char* to_string(Encoding e) {
  switch (e) {
    case Encoding::Utf8: return "utf-8";
    case Encoding::Utf8Bom: return "utf-8-bom";
    case Encoding::Utf16LeBom: return "utf-16le-bom";
  }
  return "?";
}

std::expected<Locator, std::string> parse_locator(std::string_view text) {
  Locator l;
  std::string_view rest = text;
  if (const size_t at = rest.find('@'); at != std::string_view::npos) {
    l.attribute = std::string(rest.substr(at + 1));
    rest = rest.substr(0, at);
    if (l.attribute.empty()) return std::unexpected("XML locator: empty attribute name after '@'");
  }
  if (const size_t br = rest.find('['); br != std::string_view::npos) {
    if (rest.back() != ']') return std::unexpected("XML locator: '[' without a closing ']'");
    const std::string_view num = rest.substr(br + 1, rest.size() - br - 2);
    uint32_t n = 0;
    const auto r = std::from_chars(num.data(), num.data() + num.size(), n);
    if (num.empty() || r.ec != std::errc() || r.ptr != num.data() + num.size() || n == 0)
      return std::unexpected("XML locator: occurrence must be a positive integer (1-based)");
    l.occurrence = n;
    rest = rest.substr(0, br);
  }
  if (rest.empty()) return std::unexpected("XML locator: empty element name");
  for (char c : rest)
    if (c == ' ' || c == '\t' || c == '<' || c == '>' || c == ']' || c == '/' || c == '"' || c == '\'')
      return std::unexpected("XML locator: invalid character in element name");
  l.local_name = std::string(rest);
  return l;
}

std::string format_locator(const Locator& l) {
  std::string s = l.local_name;
  if (l.occurrence != 1) s += "[" + std::to_string(l.occurrence) + "]";
  if (l.attribute != "value") s += "@" + l.attribute;
  return s;
}

namespace {

constexpr unsigned char kUtf8Bom[] = {0xEF, 0xBB, 0xBF};

bool is_ws(char16_t c) { return c == u' ' || c == u'\t' || c == u'\r' || c == u'\n'; }
bool is_name_end(char16_t c) {
  return is_ws(c) || c == u'/' || c == u'>' || c == u'=' || c == u'<' || c == u'"' || c == u'\'';
}

// Code-unit view of the document body (after the BOM). UTF-8 is scanned byte-wise: every markup character is ASCII
// and UTF-8 continuation bytes never collide with ASCII.
struct Units {
  std::u16string wide;   // UTF-16LE documents
  std::string_view narrow;
  bool is_wide = false;
  size_t size() const { return is_wide ? wide.size() : narrow.size(); }
  char16_t at(size_t i) const {
    return is_wide ? wide[i] : static_cast<char16_t>(static_cast<unsigned char>(narrow[i]));
  }
  bool starts_with(size_t i, std::string_view ascii) const {
    if (i + ascii.size() > size()) return false;
    for (size_t k = 0; k < ascii.size(); ++k)
      if (at(i + k) != static_cast<char16_t>(ascii[k])) return false;
    return true;
  }
  size_t find(size_t from, std::string_view ascii) const {
    for (size_t i = from; i + ascii.size() <= size(); ++i)
      if (starts_with(i, ascii)) return i;
    return std::string::npos;
  }
  // Text of [b, e) as UTF-8.
  std::string utf8(size_t b, size_t e) const {
    if (!is_wide) return std::string(narrow.substr(b, e - b));
    std::wstring_view w(reinterpret_cast<const wchar_t*>(wide.data() + b), e - b);
    return vi::to_utf8(w);
  }
};

std::expected<std::string, std::string> decode_entities(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  for (size_t i = 0; i < raw.size(); ++i) {
    if (raw[i] != '&') {
      out.push_back(raw[i]);
      continue;
    }
    const size_t semi = raw.find(';', i);
    if (semi == std::string_view::npos) return std::unexpected("XML: '&' without ';' in an attribute value");
    const std::string_view ent = raw.substr(i + 1, semi - i - 1);
    if (ent == "lt") out.push_back('<');
    else if (ent == "gt") out.push_back('>');
    else if (ent == "amp") out.push_back('&');
    else if (ent == "quot") out.push_back('"');
    else if (ent == "apos") out.push_back('\'');
    else if (ent.size() >= 2 && ent[0] == '#') {
      uint32_t cp = 0;
      const bool hex = ent[1] == 'x';
      const std::string_view digits = ent.substr(hex ? 2 : 1);
      const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), cp, hex ? 16 : 10);
      if (digits.empty() || r.ec != std::errc() || r.ptr != digits.data() + digits.size() || cp == 0 ||
          cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return std::unexpected("XML: invalid character reference in an attribute value");
      // UTF-8 encode (RFC 3629).
      if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
      } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
      }
    } else {
      return std::unexpected("XML: entity '&" + std::string(ent) + ";' is not predefined (no DTD entities)");
    }
    i = semi;
  }
  return out;
}

std::string escape_attr(std::string_view v, char16_t quote) {
  std::string out;
  for (char c : v) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += quote == u'"' ? "&quot;" : "\""; break;
      case '\'': out += quote == u'\'' ? "&apos;" : "'"; break;
      case '\t': out += "&#9;"; break;
      case '\n': out += "&#10;"; break;
      case '\r': out += "&#13;"; break;
      default: out.push_back(c);
    }
  }
  return out;
}

std::string local_part(const std::string& qname) {
  const size_t colon = qname.rfind(':');
  return colon == std::string::npos ? qname : qname.substr(colon + 1);
}

}  // namespace

std::expected<Document, std::string> Document::parse(std::string bytes) {
  Document d;
  d.bytes_ = std::move(bytes);
  auto r = d.scan();
  if (!r) return std::unexpected(r.error());
  return d;
}

std::expected<void, std::string> Document::scan() {
  attrs_.clear();
  const std::string& b = bytes_;
  if (b.size() >= 2 && static_cast<unsigned char>(b[0]) == 0xFE && static_cast<unsigned char>(b[1]) == 0xFF)
    return std::unexpected("XML: UTF-16BE documents are not supported");
  Units u;
  if (b.size() >= 2 && static_cast<unsigned char>(b[0]) == 0xFF && static_cast<unsigned char>(b[1]) == 0xFE) {
    if ((b.size() - 2) % 2 != 0) return std::unexpected("XML: UTF-16LE document with an odd byte count");
    encoding_ = Encoding::Utf16LeBom;
    bom_bytes_ = 2;
    u.is_wide = true;
    u.wide.resize((b.size() - 2) / 2);
    for (size_t i = 0; i < u.wide.size(); ++i)
      u.wide[i] = static_cast<char16_t>(static_cast<unsigned char>(b[2 + 2 * i]) |
                                        (static_cast<unsigned char>(b[3 + 2 * i]) << 8));
  } else if (b.size() >= 3 && std::memcmp(b.data(), kUtf8Bom, 3) == 0) {
    encoding_ = Encoding::Utf8Bom;
    bom_bytes_ = 3;
    u.narrow = std::string_view(b).substr(3);
  } else {
    encoding_ = Encoding::Utf8;
    bom_bytes_ = 0;
    u.narrow = std::string_view(b);
  }

  std::vector<std::string> stack;
  std::map<std::string, uint32_t> occurrences;
  size_t elements = 0;
  const size_t n = u.size();
  size_t pos = 0;
  while (pos < n) {
    if (u.at(pos) != u'<') {
      ++pos;
      continue;
    }
    if (u.starts_with(pos, "<?")) {
      const size_t e = u.find(pos + 2, "?>");
      if (e == std::string::npos) return std::unexpected("XML: unterminated processing instruction");
      pos = e + 2;
    } else if (u.starts_with(pos, "<!--")) {
      const size_t e = u.find(pos + 4, "-->");
      if (e == std::string::npos) return std::unexpected("XML: unterminated comment");
      pos = e + 3;
    } else if (u.starts_with(pos, "<![CDATA[")) {
      const size_t e = u.find(pos + 9, "]]>");
      if (e == std::string::npos) return std::unexpected("XML: unterminated CDATA section");
      pos = e + 3;
    } else if (u.starts_with(pos, "<!")) {
      return std::unexpected("XML: DOCTYPE / ENTITY declarations are refused");
    } else if (u.starts_with(pos, "</")) {
      size_t p = pos + 2;
      const size_t nb = p;
      while (p < n && !is_name_end(u.at(p))) ++p;
      const std::string name = u.utf8(nb, p);
      while (p < n && is_ws(u.at(p))) ++p;
      if (p >= n || u.at(p) != u'>') return std::unexpected("XML: malformed end tag");
      if (stack.empty() || stack.back() != name) return std::unexpected("XML: mismatched end tag </" + name + ">");
      stack.pop_back();
      pos = p + 1;
    } else {
      size_t p = pos + 1;
      const size_t nb = p;
      while (p < n && !is_name_end(u.at(p))) ++p;
      if (p == nb) return std::unexpected("XML: element without a name");
      const std::string qname = u.utf8(nb, p);
      const std::string local = local_part(qname);
      const uint32_t occ = ++occurrences[local];
      ++elements;
      std::vector<std::string> seen;
      bool closed = false;
      while (true) {
        while (p < n && is_ws(u.at(p))) ++p;
        if (p >= n) return std::unexpected("XML: unterminated start tag <" + qname + ">");
        const char16_t c = u.at(p);
        if (c == u'/') {
          if (p + 1 >= n || u.at(p + 1) != u'>') return std::unexpected("XML: '/' not followed by '>'");
          pos = p + 2;
          closed = true;
          break;
        }
        if (c == u'>') {
          stack.push_back(qname);
          pos = p + 1;
          closed = true;
          break;
        }
        const size_t ab = p;
        while (p < n && !is_name_end(u.at(p))) ++p;
        if (p == ab) return std::unexpected("XML: malformed attribute in <" + qname + ">");
        const std::string attr = u.utf8(ab, p);
        while (p < n && is_ws(u.at(p))) ++p;
        if (p >= n || u.at(p) != u'=') return std::unexpected("XML: attribute '" + attr + "' without '='");
        ++p;
        while (p < n && is_ws(u.at(p))) ++p;
        if (p >= n || (u.at(p) != u'"' && u.at(p) != u'\''))
          return std::unexpected("XML: attribute '" + attr + "' value is not quoted");
        const char16_t q = u.at(p);
        const size_t vb = p + 1;
        size_t ve = vb;
        while (ve < n && u.at(ve) != q) {
          if (u.at(ve) == u'<') return std::unexpected("XML: '<' inside an attribute value");
          ++ve;
        }
        if (ve >= n) return std::unexpected("XML: unterminated attribute value");
        for (const std::string& s : seen)
          if (s == attr) return std::unexpected("XML: duplicate attribute '" + attr + "'");
        seen.push_back(attr);
        auto decoded = decode_entities(u.utf8(vb, ve));
        if (!decoded) return std::unexpected(decoded.error());
        AttrRef ref;
        ref.local_name = local;
        ref.occurrence = occ;
        ref.attribute = local_part(attr);
        ref.value = std::move(*decoded);
        ref.begin = vb;
        ref.end = ve;
        ref.quote = q;
        attrs_.push_back(std::move(ref));
        p = ve + 1;
      }
      if (!closed) return std::unexpected("XML: unterminated start tag");
    }
  }
  if (!stack.empty()) return std::unexpected("XML: element <" + stack.back() + "> is never closed");
  if (elements == 0) return std::unexpected("XML: no element found");
  return {};
}

const AttrRef* Document::find(const Locator& loc) const {
  for (const AttrRef& a : attrs_)
    if (a.local_name == loc.local_name && a.occurrence == loc.occurrence && a.attribute == loc.attribute) return &a;
  return nullptr;
}

std::expected<std::string, std::string> Document::get(const Locator& loc) const {
  const AttrRef* a = find(loc);
  if (!a) return std::unexpected("XML: no element " + format_locator(loc) + " with that attribute");
  return a->value;
}

std::expected<void, std::string> Document::set(const Locator& loc, std::string_view value_utf8) {
  const AttrRef* a = find(loc);
  if (!a) return std::unexpected("XML: no element " + format_locator(loc) + " with that attribute");
  const std::wstring wide = vi::to_wide(value_utf8);
  if (!value_utf8.empty() && vi::to_utf8(wide) != value_utf8) return std::unexpected("XML: value is not valid UTF-8");
  const std::string escaped = escape_attr(value_utf8, a->quote);
  std::string encoded;
  size_t unit = 1;
  if (encoding_ == Encoding::Utf16LeBom) {
    unit = 2;
    const std::wstring we = vi::to_wide(escaped);
    for (wchar_t wc : we) {
      encoded.push_back(static_cast<char>(static_cast<uint16_t>(wc) & 0xFF));
      encoded.push_back(static_cast<char>((static_cast<uint16_t>(wc) >> 8) & 0xFF));
    }
  } else {
    encoded = escaped;
  }
  const size_t byte_b = bom_bytes_ + a->begin * unit;
  const size_t byte_e = bom_bytes_ + a->end * unit;
  std::string next;
  next.reserve(bytes_.size() + encoded.size());
  next.append(bytes_, 0, byte_b);
  next += encoded;
  next.append(bytes_, byte_e, std::string::npos);
  std::string old = std::move(bytes_);
  bytes_ = std::move(next);
  if (auto r = scan(); !r) {  // cannot happen for escaped values; keep the document unchanged if it does
    bytes_ = std::move(old);
    (void)scan();
    return std::unexpected(r.error());
  }
  return {};
}

std::vector<AttrChange> diff(const Document& before, const Document& after) {
  using Key = std::tuple<std::string, uint32_t, std::string>;
  std::map<Key, const AttrRef*> b, a;
  for (const AttrRef& r : before.attributes()) b[{r.local_name, r.occurrence, r.attribute}] = &r;
  for (const AttrRef& r : after.attributes()) a[{r.local_name, r.occurrence, r.attribute}] = &r;
  std::vector<AttrChange> out;
  for (const AttrRef& r : before.attributes()) {
    const auto it = a.find({r.local_name, r.occurrence, r.attribute});
    if (it == a.end()) {
      out.push_back({r.local_name, r.occurrence, r.attribute, r.value, std::nullopt});
    } else if (it->second->value != r.value) {
      out.push_back({r.local_name, r.occurrence, r.attribute, r.value, it->second->value});
    }
  }
  for (const AttrRef& r : after.attributes())
    if (!b.contains({r.local_name, r.occurrence, r.attribute}))
      out.push_back({r.local_name, r.occurrence, r.attribute, std::nullopt, r.value});
  return out;
}

}  // namespace vi::tune::xml
