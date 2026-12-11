// test_code_object_malformed: the code-object reader and the MessagePack reader reject malformed input with an
// error and the offset where it was detected - truncated headers, bad e_machine, section-table overflow, string /
// symbol / note overflow, missing or wrong entry relocations, MessagePack depth and count bombs - and never crash
// on randomly corrupted images. Valid synthetic ET_REL and ET_DYN objects parse.
#include <cstdio>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/code_object.h"
#include "vi/gpu_xlat/msgpack.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

// ---- MessagePack writers (spec "Formats")
void mp_str(std::vector<uint8_t>& b, std::string_view s) {
  b.push_back(static_cast<uint8_t>(0xa0 | s.size()));  // fixstr (< 32 bytes)
  b.insert(b.end(), s.begin(), s.end());
}
void mp_map(std::vector<uint8_t>& b, uint8_t n) { b.push_back(static_cast<uint8_t>(0x80 | n)); }
void mp_arr(std::vector<uint8_t>& b, uint8_t n) { b.push_back(static_cast<uint8_t>(0x90 | n)); }
void mp_uint(std::vector<uint8_t>& b, uint8_t v) { b.push_back(v); }  // positive fixint (< 128)

std::vector<uint8_t> metadata_doc() {
  std::vector<uint8_t> b;
  mp_map(b, 2);
  mp_str(b, "amdhsa.kernels");
  mp_arr(b, 1);
  mp_map(b, 3);
  mp_str(b, ".name");
  mp_str(b, "k");
  mp_str(b, ".symbol");
  mp_str(b, "k.kd");
  mp_str(b, ".wavefront_size");
  mp_uint(b, 32);
  mp_str(b, "amdhsa.version");
  mp_arr(b, 2);
  mp_uint(b, 1);
  mp_uint(b, 2);
  return b;
}

constexpr uint32_t kShtProgbits = 1, kShtSymtab = 2, kShtStrtab = 3, kShtRela = 4, kShtNote = 7;
constexpr uint16_t kEtRel = 1, kEtDyn = 3;
constexpr uint8_t kSttObject = 1, kSttFunc = 2, kStbGlobal = 1;

struct SynthOptions {
  uint16_t e_type = kEtRel;
  uint16_t e_machine = code_object::kEmAmdgpu;
  bool with_reloc = true;
  uint32_t reloc_type = code_object::kRelocAmdgpuRel64;
  uint32_t reloc_sym = 1;
  int64_t reloc_addend = 16;
  int64_t kd_entry = 0;     // KERNEL_CODE_ENTRY_BYTE_OFFSET
  uint64_t kd_size = 64;
  std::vector<uint8_t> note;  // replaces the metadata note section when non-empty
};

// Sections: 1 .text, 2 .rodata, 3 .rela.rodata, 4 .note, 5 .symtab, 6 .strtab, 7 .shstrtab (added by build_elf).
std::vector<uint8_t> synth(const SynthOptions& o = {}) {
  const bool dyn = o.e_type == kEtDyn;
  const uint64_t text_addr = dyn ? 0x1000 : 0, ro_addr = dyn ? 0x2000 : 0;
  ElfSection text{".text", kShtProgbits, 6, text_addr, {0x00, 0x00, 0x81, 0xBF}, 0, 0, 256, 0};  // s_endpgm
  std::vector<uint8_t> kd(64, 0);
  put<int64_t>(kd, 16, o.kd_entry);
  put<uint32_t>(kd, 48, 0x00030000u);  // RSRC1 FLOAT_DENORM_MODE_32 = 3
  put<uint16_t>(kd, 56, 0x409);
  ElfSection rodata{".rodata", kShtProgbits, 2, ro_addr, kd, 0, 0, 64, 0};
  std::vector<uint8_t> rela;
  if (o.with_reloc) {
    append<uint64_t>(rela, 16);
    append<uint64_t>(rela, (uint64_t{o.reloc_sym} << 32) | o.reloc_type);
    append<int64_t>(rela, o.reloc_addend);
  }
  ElfSection relasec{".rela.rodata", kShtRela, 0, 0, rela, 5, 2, 8, 24};
  ElfSection note{".note", kShtNote, 2, 0, o.note.empty() ? note_bytes(std::string_view("AMDGPU\0", 7),
                                                                       code_object::kNtAmdgpuMetadata, metadata_doc())
                                                          : o.note,
                  0, 0, 4, 0};
  std::vector<uint8_t> strtab{0};
  auto add_str = [&](std::string_view s) {
    const uint32_t off = static_cast<uint32_t>(strtab.size());
    strtab.insert(strtab.end(), s.begin(), s.end());
    strtab.push_back(0);
    return off;
  };
  const uint32_t n_k = add_str("k"), n_kd = add_str("k.kd");
  std::vector<uint8_t> sym(24, 0);  // null symbol
  auto add_sym = [&](uint32_t name, uint8_t type, uint16_t shndx, uint64_t value, uint64_t size) {
    append<uint32_t>(sym, name);
    sym.push_back(static_cast<uint8_t>(kStbGlobal << 4 | type));
    sym.push_back(3);  // STV_PROTECTED
    append<uint16_t>(sym, shndx);
    append<uint64_t>(sym, value);
    append<uint64_t>(sym, size);
  };
  add_sym(n_k, kSttFunc, 1, text_addr, 4);
  add_sym(n_kd, kSttObject, 2, ro_addr, o.kd_size);
  ElfSection symtab{".symtab", kShtSymtab, 0, 0, sym, 6, 1, 8, 24};
  ElfSection strsec{".strtab", kShtStrtab, 0, 0, strtab, 0, 0, 1, 0};
  return build_elf(o.e_type, o.e_machine, {text, rodata, relasec, note, symtab, strsec});
}

uint64_t shoff_of(const std::vector<uint8_t>& img) {
  uint64_t v = 0;
  std::memcpy(&v, img.data() + 40, 8);
  return v;
}
uint64_t shdr(size_t index) { return index * 64; }  // relative to e_shoff

void expect_error(const std::vector<uint8_t>& img, std::string_view needle, std::optional<uint64_t> offset = {}) {
  auto r = code_object::parse(img);
  VI_REQUIRE(!r.has_value());
  const auto& e = r.error();
  if (e.message.find(needle) == std::string::npos || (offset && e.offset != *offset)) {
    std::fprintf(stderr, "    got '%s' at 0x%llx, expected '%.*s'%s\n", e.message.c_str(),
                 static_cast<unsigned long long>(e.offset), static_cast<int>(needle.size()), needle.data(),
                 offset ? " at the given offset" : "");
  }
  VI_CHECK(e.message.find(needle) != std::string::npos);
  if (offset) VI_CHECK_EQ(e.offset, *offset);
}

}  // namespace

VI_TEST(code_object_synthetic_valid) {
  auto rel = code_object::parse(synth());
  if (!rel) std::fprintf(stderr, "    %s\n", rel.error().message.c_str());
  VI_REQUIRE(rel.has_value());
  VI_REQUIRE(rel->kernels.size() == 1);
  VI_CHECK_EQ(rel->kernels[0].name, std::string("k"));
  VI_CHECK_EQ(rel->kernels[0].kd.kernel_code_properties, uint16_t{0x409});
  VI_CHECK_EQ(rel->kernels[0].kd.float_denorm_mode_32, uint8_t{3});
  auto meta = code_object::kernel_metadata(*rel);
  VI_REQUIRE(meta.has_value() && meta->size() == 1);
  VI_CHECK_EQ((*meta)[0].wavefront_size, uint64_t{32});

  SynthOptions dyn;
  dyn.e_type = kEtDyn;
  dyn.with_reloc = false;
  dyn.kd_entry = 0x1000 - 0x2000;  // entry = .text (0x1000) relative to the descriptor (0x2000)
  auto d = code_object::parse(synth(dyn));
  if (!d) std::fprintf(stderr, "    %s\n", d.error().message.c_str());
  VI_REQUIRE(d.has_value());
  VI_CHECK_EQ(d->kernels[0].code_vaddr, uint64_t{0x1000});
  VI_CHECK_EQ(d->kernels[0].code.size(), size_t{4});
}

VI_TEST(code_object_malformed_headers) {
  const auto good = synth();
  for (size_t n : {size_t{0}, size_t{4}, size_t{63}}) {
    expect_error(std::vector<uint8_t>(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n)),
                 "truncated ELF header", 0);
  }
  auto bad = good;
  bad[1] = 'X';
  expect_error(bad, "bad magic", 0);
  bad = good;
  bad[4] = 1;  // ELFCLASS32
  expect_error(bad, "ELFCLASS64", 4);
  SynthOptions o;
  o.e_machine = 62;  // EM_X86_64
  expect_error(synth(o), "is not EM_AMDGPU", 18);
  bad = good;
  put<uint16_t>(bad, 16, 2);  // ET_EXEC
  expect_error(bad, "neither ET_REL nor ET_DYN", 16);
}

VI_TEST(code_object_malformed_section_table) {
  const auto good = synth();
  auto bad = good;
  const uint64_t near_end = good.size() - 10;
  put<uint64_t>(bad, 40, near_end);
  expect_error(bad, "section header table overflows", near_end);
  bad = good;
  put<uint64_t>(bad, 40, ~uint64_t{0} - 8);  // offset + size wraps around
  expect_error(bad, "section header table overflows", ~uint64_t{0} - 8);
  bad = good;
  put<uint16_t>(bad, 60, 0);
  expect_error(bad, "no section header table");
  bad = good;
  put<uint16_t>(bad, 58, 40);
  expect_error(bad, "e_shentsize", 58);
  bad = good;
  put<uint16_t>(bad, 62, 1);  // e_shstrndx -> .text, not a string table
  expect_error(bad, "e_shstrndx");
  // Section data beyond the image (.note size).
  bad = good;
  const uint64_t so = shoff_of(good);
  put<uint64_t>(bad, so + shdr(4) + 32, uint64_t{1} << 40);
  expect_error(bad, "section 4 data overflows", so + shdr(4));
  // Section name offset outside .shstrtab.
  bad = good;
  put<uint32_t>(bad, so + shdr(2), 0xFFFFu);
  expect_error(bad, "outside the string table");
  // Symbol table entry size.
  bad = good;
  put<uint64_t>(bad, so + shdr(5) + 56, 16);
  expect_error(bad, "symbol table entry size");
}

VI_TEST(code_object_malformed_symbols_and_relocations) {
  SynthOptions o;
  o.kd_size = 32;
  expect_error(synth(o), "is not 64 bytes");
  o = {};
  o.with_reloc = false;
  expect_error(synth(o), "no relocation for KERNEL_CODE_ENTRY_BYTE_OFFSET");
  o = {};
  o.reloc_type = 1;
  expect_error(synth(o), "is not R_AMDGPU_REL64");
  o = {};
  o.reloc_sym = 2;  // the descriptor symbol, not the kernel
  expect_error(synth(o), "does not target");
  o = {};
  o.reloc_addend = 20;
  expect_error(synth(o), "has addend 20");
  o = {};
  o.e_type = kEtDyn;
  o.with_reloc = false;
  o.kd_entry = 0x40;  // points into .rodata, not at the kernel
  expect_error(synth(o), "KERNEL_CODE_ENTRY_BYTE_OFFSET of k.kd points to");
  // Symbol value beyond its section.
  auto bad = synth();
  const uint64_t so = shoff_of(bad);
  uint64_t symoff = 0;
  std::memcpy(&symoff, bad.data() + so + shdr(5) + 24, 8);
  put<uint64_t>(bad, symoff + 24 * 1 + 8, 0x1000);  // k.st_value
  expect_error(bad, "overflows its section");
}

VI_TEST(code_object_malformed_notes) {
  SynthOptions o;
  // Descriptor size far beyond the section.
  std::vector<uint8_t> n = note_bytes(std::string_view("AMDGPU\0", 7), code_object::kNtAmdgpuMetadata, metadata_doc());
  put<uint32_t>(n, 4, 0x7FFFFFF0u);
  o.note = n;
  expect_error(synth(o), "note descriptor overflows");
  // Name size beyond the section.
  n = note_bytes(std::string_view("AMDGPU\0", 7), code_object::kNtAmdgpuMetadata, metadata_doc());
  put<uint32_t>(n, 0, 0xFFFFFFFFu);
  o.note = n;
  expect_error(synth(o), "note name overflows");
  // Fewer than 12 bytes left for a header.
  o.note = {1, 2, 3, 4, 5, 6, 7, 8};
  expect_error(synth(o), "note header overflows");
  // MessagePack depth bomb inside the metadata note: 1000 nested arrays.
  std::vector<uint8_t> bomb(1000, 0x91);
  bomb.push_back(0xc0);
  o.note = note_bytes(std::string_view("AMDGPU\0", 7), code_object::kNtAmdgpuMetadata, bomb);
  expect_error(synth(o), "NT_AMDGPU_METADATA: containers nested deeper than 32");
  // Metadata that is not a map.
  o.note = note_bytes(std::string_view("AMDGPU\0", 7), code_object::kNtAmdgpuMetadata, {0x91, 0x01});
  expect_error(synth(o), "is not a map");
  // Other owners / types are skipped.
  o.note = note_bytes(std::string_view("GNU\0", 4), 1, {1, 2, 3, 4});
  auto r = code_object::parse(synth(o));
  VI_REQUIRE(r.has_value());
  VI_CHECK(r->metadata.is_null());
}

VI_TEST(code_object_malformed_msgpack) {
  auto rejects = [](std::vector<uint8_t> d, std::string_view needle, std::optional<size_t> off = {}) {
    auto r = msgpack::parse(d);
    VI_REQUIRE(!r.has_value());
    if (r.error().message.find(needle) == std::string::npos) {
      std::fprintf(stderr, "    got '%s' at %zu\n", r.error().message.c_str(), r.error().offset);
    }
    VI_CHECK(r.error().message.find(needle) != std::string::npos);
    if (off) VI_CHECK_EQ(r.error().offset, *off);
  };
  std::vector<uint8_t> deep(33, 0x91);
  deep.push_back(0xc0);
  rejects(deep, "nested deeper than 32", 33);  // the 33rd container starts at byte 32; its count byte is read
  std::vector<uint8_t> ok32(32, 0x91);
  ok32.push_back(0xc0);
  VI_CHECK(msgpack::parse(ok32).has_value());  // exactly 32 levels are allowed
  std::vector<uint8_t> map_bomb(10000, 0x81);  // 10000 nested single-entry maps (key would be the next map)
  rejects(map_bomb, "");
  rejects({0xdd, 0xff, 0xff, 0xff, 0xff, 0x01}, "array count exceeds", 5);
  rejects({0xdf, 0xff, 0xff, 0xff, 0xff, 0xa1, 'a'}, "map count exceeds", 5);
  rejects({0xdb, 0xff, 0xff, 0xff, 0xff, 'a'}, "string runs past", 5);
  rejects({0xc6, 0x00, 0x00, 0x10, 0x00, 0x00}, "bin runs past", 5);
  rejects({0xcf, 0x01, 0x02}, "unexpected end of data");
  rejects({0xc1}, "unsupported MessagePack type byte 0xc1", 0);
  rejects({0xd4, 0x01, 0x02}, "unsupported MessagePack type byte 0xd4", 0);
  rejects({0x01, 0x02}, "trailing bytes", 1);
  rejects({0x81, 0x01, 0x02}, "map key is not a string", 1);
  rejects({0x82, 0xa1, 'k', 0x01, 0xa1, 'k', 0x02}, "duplicate map key 'k'", 4);
  rejects({}, "empty");
}

// Amplification: N ".kd" symbols aliasing ONE descriptor, ONE long name and ONE whole-.text function would make
// the reader copy N x (code + names) bytes - a 2 MiB file could demand tens of GiB (std::bad_alloc escaping a
// "nothing throws" API). The copy budget (4x the image + 64 KiB) rejects it with an offset; correctness only.
VI_TEST(code_object_malformed_aliased_kernels_rejected) {
  auto aliased = [](size_t n_kd, size_t text_size) {
    ElfSection text{".text", kShtProgbits, 6, 0x10000, std::vector<uint8_t>(text_size, 0), 0, 0, 256, 0};
    std::vector<uint8_t> kd(64, 0);
    put<int64_t>(kd, 16, int64_t{0x10000} - int64_t{0x1000});  // ET_DYN: entry = .text, relative to the descriptor
    ElfSection rodata{".rodata", kShtProgbits, 2, 0x1000, kd, 0, 0, 64, 0};
    const std::string name(512, 'k');
    std::vector<uint8_t> strtab{0};
    strtab.insert(strtab.end(), name.begin(), name.end());
    strtab.push_back(0);
    const uint32_t n_kd_name = static_cast<uint32_t>(strtab.size());
    strtab.insert(strtab.end(), name.begin(), name.end());
    for (char c : std::string_view(".kd")) strtab.push_back(static_cast<uint8_t>(c));
    strtab.push_back(0);
    std::vector<uint8_t> sym(24, 0);
    auto add_sym = [&](uint32_t nm, uint8_t type, uint16_t shndx, uint64_t value, uint64_t size) {
      append<uint32_t>(sym, nm);
      sym.push_back(static_cast<uint8_t>(kStbGlobal << 4 | type));
      sym.push_back(3);
      append<uint16_t>(sym, shndx);
      append<uint64_t>(sym, value);
      append<uint64_t>(sym, size);
    };
    add_sym(1, kSttFunc, 1, 0x10000, text_size);
    for (size_t i = 0; i < n_kd; ++i) add_sym(n_kd_name, kSttObject, 2, 0x1000, 64);
    ElfSection symtab{".symtab", kShtSymtab, 0, 0, sym, 4, 1, 8, 24};
    ElfSection strsec{".strtab", kShtStrtab, 0, 0, strtab, 0, 0, 1, 0};
    return build_elf(kEtDyn, code_object::kEmAmdgpu, {text, rodata, symtab, strsec});
  };
  // A few aliases fit the budget (the reader does not police duplicates as such) ...
  auto few = code_object::parse(aliased(2, 4096));
  if (!few) std::fprintf(stderr, "    %s\n", few.error().message.c_str());
  VI_REQUIRE(few.has_value());
  VI_CHECK_EQ(few->kernels.size(), size_t{2});
  // ... 400 aliases of a 4 KiB function need ~2 MiB of copies from a ~25 KiB image: rejected.
  const auto bomb = aliased(400, 4096);
  VI_CHECK(bomb.size() < 32 * 1024);
  expect_error(bomb, "expands beyond 4x its size");
}

// String tables are indexed once: an unterminated name is reported (with the table's offset + name offset).
VI_TEST(code_object_malformed_unterminated_names) {
  auto img = synth();
  const uint64_t so = shoff_of(img);
  uint64_t str_off = 0, str_size = 0;
  std::memcpy(&str_off, img.data() + so + shdr(6) + 24, 8);
  std::memcpy(&str_size, img.data() + so + shdr(6) + 32, 8);
  img[str_off + str_size - 1] = 'x';  // the last name ("k.kd") loses its NUL
  expect_error(img, "not NUL-terminated", str_off + 3);  // "\0k\0" precede "k.kd"
}

// A relocation section linked to another symbol table does not describe this table's symbols (r_sym would index
// the wrong table): the entry relocation is then missing.
VI_TEST(code_object_malformed_relocation_other_symtab) {
  auto img = synth();
  const uint64_t so = shoff_of(img);
  put<uint32_t>(img, so + shdr(3) + 40, 6);  // .rela.rodata sh_link -> .strtab instead of .symtab (5)
  expect_error(img, "no relocation for KERNEL_CODE_ENTRY_BYTE_OFFSET");
}

VI_TEST(code_object_msgpack_keys_and_value_limit) {
  // 5000 distinct str-16 keys parse; the same map with its last key repeated reports the duplicate at that key.
  auto build = [](size_t n, bool dup_last) {
    std::vector<uint8_t> d{0xde, static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
    size_t last_key_pos = 0;
    for (size_t i = 0; i < n; ++i) {
      const size_t k = (dup_last && i + 1 == n) ? 0 : i;
      last_key_pos = d.size();
      d.insert(d.end(), {0xa3, 'k', static_cast<uint8_t>(k >> 8), static_cast<uint8_t>(k), 0xc0});
    }
    return std::pair{d, last_key_pos};
  };
  auto [ok_doc, unused] = build(5000, false);
  (void)unused;
  auto ok = msgpack::parse(ok_doc);
  VI_REQUIRE(ok.has_value());
  VI_CHECK_EQ(ok->as_object()->size(), size_t{5000});
  auto [dup_doc, dup_pos] = build(5000, true);
  auto dup = msgpack::parse(dup_doc);
  VI_REQUIRE(!dup.has_value());
  VI_CHECK(dup.error().message.find("duplicate map key") != std::string::npos);
  VI_CHECK_EQ(dup.error().offset, dup_pos);
  // bin is not a key format, even though it decodes to a (hex) string.
  auto bin_key = msgpack::parse(std::vector<uint8_t>{0x81, 0xc4, 0x01, 'k', 0x01});
  VI_REQUIRE(!bin_key.has_value());
  VI_CHECK(bin_key.error().message.find("map key is not a string") != std::string::npos);
  VI_CHECK_EQ(bin_key.error().offset, size_t{1});
  // max_values bounds what a small input can make the reader allocate (each value is a vi::json::Value).
  std::vector<uint8_t> arr{0xdc, 0x01, 0x00};  // array16 of 256 empty arrays
  arr.insert(arr.end(), 256, 0x90);
  msgpack::Options lim;
  lim.max_values = 100;
  auto big = msgpack::parse(arr, lim);
  VI_REQUIRE(!big.has_value());
  VI_CHECK(big.error().message.find("more than 100 MessagePack values") != std::string::npos);
  VI_CHECK(msgpack::parse(arr).has_value());  // the default limit admits it
}

// Random corruption of a valid object never crashes the reader (it either parses or reports an error).
VI_TEST(code_object_malformed_random_corruption) {
  const auto good = synth();
  std::mt19937_64 rng(0x5EED0C0Du);
  size_t rejected = 0;
  for (size_t n = 0; n < 20000; ++n) {
    auto img = good;
    const size_t flips = 1 + rng() % 8;
    for (size_t f = 0; f < flips; ++f) img[rng() % img.size()] ^= static_cast<uint8_t>(1u << (rng() % 8));
    if (rng() % 8 == 0) img.resize(rng() % img.size());
    auto r = code_object::parse(img);
    if (!r) {
      ++rejected;
      VI_CHECK(!r.error().message.empty());
      continue;
    }
    for (const auto& k : r->kernels) VI_CHECK(k.code.size() == k.code_size);
  }
  std::printf("    random corruption: %zu of 20000 rejected\n", rejected);
  VI_CHECK(rejected > 0);
}
