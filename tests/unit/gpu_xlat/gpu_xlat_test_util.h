#pragma once
// Shared helpers for the vi_gpu_xlat tests: the committed gfx1030 corpus (tests/gpu_corpus, VI_GPU_CORPUS_DIR),
// llvm-objdump listing parsing, the reviewed LLVM mnemonic alias table and a tiny ELF64 image builder for
// synthetic / malformed code objects.
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/fs.h"
#include "vi/core/json.h"
#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/gpu_xlat/decoder.h"

#ifndef VI_GPU_CORPUS_DIR
#error "VI_GPU_CORPUS_DIR must be defined (tests/unit/gpu_xlat/CMakeLists.txt)"
#endif

namespace vi::gpu_xlat::test {

inline std::filesystem::path corpus_dir() { return std::filesystem::path(VI_GPU_CORPUS_DIR); }
inline std::filesystem::path tests_dir() { return std::filesystem::path(VI_GPU_XLAT_TEST_DIR); }

inline std::vector<uint8_t> read_bytes(const std::filesystem::path& p) {
  auto r = vi::fs::read_file(p);
  VI_REQUIRE(r.has_value());
  return std::vector<uint8_t>(r->begin(), r->end());
}

inline std::string read_text(const std::filesystem::path& p) {
  auto r = vi::fs::read_file(p);
  VI_REQUIRE(r.has_value());
  std::string s = std::move(*r);
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c != '\r') out += c;
  }
  return out;
}

inline vi::json::Value read_json(const std::filesystem::path& p) {
  auto v = vi::json::parse(read_text(p));
  VI_REQUIRE(v.has_value());
  return std::move(*v);
}

inline vi::json::Value corpus_manifest() { return read_json(corpus_dir() / "out" / "manifest.json"); }

// The decoder tests need the generated tables; without the AMD XML (OA-3 unmet) they cannot run.
inline void require_tables() {
  if (!vi::gpu_xlat::tables_available()) VI_SKIP(vi::gpu_xlat::isa::kTablesUnavailable);
}

inline std::string trim(std::string_view s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
  return std::string(s.substr(a, b - a));
}

// Collapses whitespace runs to one space and trims.
inline std::string normalize(std::string_view s) {
  std::string out;
  bool space = false;
  for (char c : s) {
    if (c == ' ' || c == '\t') {
      space = true;
      continue;
    }
    if (space && !out.empty()) out += ' ';
    space = false;
    out += c;
  }
  return out;
}

inline std::string lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

// One instruction line of an llvm-objdump-18 listing:
//   "\t<text>   // <16-hex address>: <8-hex dword> [<8-hex dword>...] [<symbol+0x..>]"
struct ListingLine {
  uint64_t addr = 0;
  std::vector<uint32_t> words;
  std::string text;      // instruction text, normalised (mnemonic + operands + modifiers)
  std::string mnemonic;  // first token of text
  size_t line_no = 0;
};

inline std::vector<ListingLine> parse_listing(const std::string& listing) {
  std::vector<ListingLine> out;
  size_t line_no = 0;
  size_t pos = 0;
  while (pos <= listing.size()) {
    const size_t nl = listing.find('\n', pos);
    const std::string line = listing.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    pos = nl == std::string::npos ? listing.size() + 1 : nl + 1;
    ++line_no;
    if (line.empty() || line[0] != '\t') continue;
    const size_t cm = line.find("//");
    if (cm == std::string::npos) continue;
    ListingLine l;
    l.line_no = line_no;
    l.text = normalize(line.substr(0, cm));
    l.mnemonic = l.text.substr(0, l.text.find(' '));
    std::string rest = trim(line.substr(cm + 2));
    const size_t colon = rest.find(':');
    VI_REQUIRE(colon != std::string::npos);
    l.addr = std::stoull(rest.substr(0, colon), nullptr, 16);
    size_t p = colon + 1;
    while (p < rest.size()) {
      while (p < rest.size() && rest[p] == ' ') ++p;
      if (p + 8 > rest.size() || rest[p] == '<') break;
      const std::string tok = rest.substr(p, 8);
      if (tok.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos) break;
      l.words.push_back(static_cast<uint32_t>(std::stoul(tok, nullptr, 16)));
      p += 8;
    }
    out.push_back(std::move(l));
  }
  return out;
}

// ---- reviewed LLVM -> AMD XML mnemonic mapping (tests/unit/gpu_xlat/llvm_mnemonic_aliases.json)
struct SuffixRule {
  std::string suffix;
  std::vector<std::string> families;  // empty = any
  std::vector<std::string> variants;  // empty = any
  std::string reason;
};
struct NameAlias {
  std::string llvm;
  std::string amd;
  std::string reason;
};
struct Aliases {
  std::vector<SuffixRule> suffixes;
  std::vector<NameAlias> names;
};

inline std::vector<std::string> string_list(const vi::json::Value* v) {
  std::vector<std::string> out;
  if (v == nullptr || v->as_array() == nullptr) return out;
  for (const auto& e : *v->as_array()) {
    if (e.as_string() != nullptr) out.push_back(*e.as_string());
  }
  return out;
}

inline Aliases load_aliases() {
  const vi::json::Value doc = read_json(tests_dir() / "llvm_mnemonic_aliases.json");
  Aliases a;
  const vi::json::Value* sfx = doc.find("suffixes");
  const vi::json::Value* names = doc.find("names");
  VI_REQUIRE(sfx != nullptr && sfx->as_array() != nullptr && names != nullptr && names->as_array() != nullptr);
  for (const auto& e : *sfx->as_array()) {
    SuffixRule r;
    r.suffix = e.find("suffix") && e.find("suffix")->as_string() ? *e.find("suffix")->as_string() : "";
    r.families = string_list(e.find("families"));
    r.variants = string_list(e.find("variants"));
    r.reason = e.find("reason") && e.find("reason")->as_string() ? *e.find("reason")->as_string() : "";
    a.suffixes.push_back(std::move(r));
  }
  for (const auto& e : *names->as_array()) {
    NameAlias n;
    n.llvm = e.find("llvm") && e.find("llvm")->as_string() ? *e.find("llvm")->as_string() : "";
    n.amd = e.find("amd") && e.find("amd")->as_string() ? *e.find("amd")->as_string() : "";
    n.reason = e.find("reason") && e.find("reason")->as_string() ? *e.find("reason")->as_string() : "";
    a.names.push_back(std::move(n));
  }
  return a;
}

inline const char* variant_name(isa::Variant v) {
  switch (v) {
    case isa::Variant::Base: return "Base";
    case isa::Variant::Literal: return "Literal";
    case isa::Variant::Sdwa: return "Sdwa";
    case isa::Variant::Dpp8: return "Dpp8";
    case isa::Variant::Dpp16: return "Dpp16";
    case isa::Variant::Nsa: return "Nsa";
  }
  return "?";
}

struct MappedMnemonic {
  std::string amd;                  // expected lower-case AMD XML name
  const SuffixRule* rule = nullptr; // suffix rule applied (nullptr = none)
  const NameAlias* alias = nullptr; // name alias applied (nullptr = none)
};

inline MappedMnemonic map_mnemonic(const Aliases& a, const std::string& llvm) {
  MappedMnemonic m;
  for (const auto& n : a.names) {
    if (n.llvm == llvm) {
      m.amd = n.amd;
      m.alias = &n;
      return m;
    }
  }
  m.amd = llvm;
  for (const auto& r : a.suffixes) {
    if (llvm.size() > r.suffix.size() && llvm.compare(llvm.size() - r.suffix.size(), r.suffix.size(), r.suffix) == 0) {
      m.amd = llvm.substr(0, llvm.size() - r.suffix.size());
      m.rule = &r;
      break;
    }
  }
  return m;
}

inline bool contains(const std::vector<std::string>& v, std::string_view s) {
  for (const auto& e : v) {
    if (e == s) return true;
  }
  return false;
}

// ---- minimal ELF64 little-endian image builder (synthetic and malformed code objects)
struct ElfSection {
  std::string name;
  uint32_t type = 0;
  uint64_t flags = 0;
  uint64_t addr = 0;
  std::vector<uint8_t> data;
  uint32_t link = 0;
  uint32_t info = 0;
  uint64_t align = 1;
  uint64_t entsize = 0;
};

template <class T>
void put(std::vector<uint8_t>& b, size_t off, T v) {
  if (b.size() < off + sizeof(T)) b.resize(off + sizeof(T));
  std::memcpy(b.data() + off, &v, sizeof(T));
}

template <class T>
void append(std::vector<uint8_t>& b, T v) {
  put(b, b.size(), v);
}

// Section 0 (SHT_NULL) and the section-name string table (last section) are added automatically.
inline std::vector<uint8_t> build_elf(uint16_t e_type, uint16_t e_machine, std::vector<ElfSection> sections) {
  std::vector<uint8_t> shstr{0};
  std::vector<uint32_t> name_off;
  sections.insert(sections.begin(), ElfSection{});
  ElfSection strsec;
  strsec.name = ".shstrtab";
  strsec.type = 3;  // SHT_STRTAB
  sections.push_back(strsec);
  for (auto& s : sections) {
    if (s.name.empty()) {
      name_off.push_back(0);
      continue;
    }
    name_off.push_back(static_cast<uint32_t>(shstr.size()));
    shstr.insert(shstr.end(), s.name.begin(), s.name.end());
    shstr.push_back(0);
  }
  sections.back().data = shstr;
  std::vector<uint8_t> img(64, 0);
  std::vector<uint64_t> offs;
  for (auto& s : sections) {
    while (img.size() % 16) img.push_back(0);
    offs.push_back(img.size());
    img.insert(img.end(), s.data.begin(), s.data.end());
  }
  while (img.size() % 8) img.push_back(0);
  const uint64_t shoff = img.size();
  for (size_t i = 0; i < sections.size(); ++i) {
    const auto& s = sections[i];
    append<uint32_t>(img, name_off[i]);
    append<uint32_t>(img, s.type);
    append<uint64_t>(img, s.flags);
    append<uint64_t>(img, s.addr);
    append<uint64_t>(img, i == 0 ? 0 : offs[i]);
    append<uint64_t>(img, s.data.size());
    append<uint32_t>(img, s.link);
    append<uint32_t>(img, s.info);
    append<uint64_t>(img, s.align);
    append<uint64_t>(img, s.entsize);
  }
  const uint8_t ident[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 64, 3, 0, 0, 0, 0, 0, 0, 0};
  std::memcpy(img.data(), ident, 16);
  put<uint16_t>(img, 16, e_type);
  put<uint16_t>(img, 18, e_machine);
  put<uint32_t>(img, 20, 1);
  put<uint64_t>(img, 40, shoff);
  put<uint16_t>(img, 52, 64);
  put<uint16_t>(img, 58, 64);
  put<uint16_t>(img, 60, static_cast<uint16_t>(sections.size()));
  put<uint16_t>(img, 62, static_cast<uint16_t>(sections.size() - 1));
  return img;
}

inline std::vector<uint8_t> note_bytes(std::string_view owner_with_nul, uint32_t type, const std::vector<uint8_t>& desc) {
  std::vector<uint8_t> n;
  append<uint32_t>(n, static_cast<uint32_t>(owner_with_nul.size()));
  append<uint32_t>(n, static_cast<uint32_t>(desc.size()));
  append<uint32_t>(n, type);
  n.insert(n.end(), owner_with_nul.begin(), owner_with_nul.end());
  while (n.size() % 4) n.push_back(0);
  n.insert(n.end(), desc.begin(), desc.end());
  while (n.size() % 4) n.push_back(0);
  return n;
}

}  // namespace vi::gpu_xlat::test
