// ELF64 parser tests on a synthetic image built with plain struct writes, plus truncation / corruption
// robustness (malformed input must yield errors or warnings, never crashes).
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

#include "vi/core/test.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/compat.h"
#include "vi/recomp/elf_types.h"
#include "vi/recomp/image.h"

using namespace vi::recomp;
namespace E = vi::recomp::elf;

namespace {

struct StrTab {
  std::string data{'\0'};
  uint32_t add(const std::string& s) {
    const auto off = static_cast<uint32_t>(data.size());
    data += s;
    data += '\0';
    return off;
  }
};

struct Builder {
  std::vector<uint8_t> buf;
  explicit Builder(size_t n) : buf(n, 0) {}
  template <class T>
  void put(size_t off, const T& v) {
    std::memcpy(buf.data() + off, &v, sizeof v);
  }
  void bytes(size_t off, std::initializer_list<uint8_t> b) { std::copy(b.begin(), b.end(), buf.begin() + off); }
  void str(size_t off, const std::string& s) { std::memcpy(buf.data() + off, s.data(), s.size()); }
};

constexpr uint64_t kBase = 0x400000;
constexpr size_t kShOff = 0x1300;
constexpr int kNumSections = 13;

// Layout (file offset -> vaddr): first PT_LOAD maps [0,0x500) at 0x400000 (r-x), second maps
// [0x1000,0x1200) at 0x401000 with memsz 0x300 (rw-, last 0x100 bytes .bss), PT_DYNAMIC at 0x401100.
std::vector<uint8_t> build_elf(uint16_t e_type = E::ET_DYN) {
  Builder b(kShOff + kNumSections * sizeof(E::Shdr));
  StrTab dynstr, strtab, shstr;
  const uint32_t s_libc = dynstr.add("libc.so.6"), s_exp = dynstr.add("exported_fn"), s_puts = dynstr.add("puts"),
                 s_data = dynstr.add("data_import"), s_libm = dynstr.add("libm.so.6");
  const uint32_t s_start = strtab.add("_start"), s_local = strtab.add("local_fn");

  E::Ehdr eh{};
  const uint8_t ident[16] = {0x7F, 'E', 'L', 'F', E::ELFCLASS64, E::ELFDATA2LSB, E::EV_CURRENT, 0};
  std::memcpy(eh.ident, ident, 16);
  eh.type = e_type;
  eh.machine = E::EM_X86_64;
  eh.version = 1;
  eh.entry = kBase + 0x200;
  eh.phoff = 0x40;
  eh.shoff = kShOff;
  eh.ehsize = sizeof(E::Ehdr);
  eh.phentsize = sizeof(E::Phdr);
  eh.phnum = 3;
  eh.shentsize = sizeof(E::Shdr);
  eh.shnum = kNumSections;
  eh.shstrndx = 12;
  b.put(0, eh);

  const E::Phdr ph[3] = {
      {E::PT_LOAD, E::PF_R | E::PF_X, 0, kBase, kBase, 0x500, 0x500, 0x1000},
      {E::PT_LOAD, E::PF_R | E::PF_W, 0x1000, kBase + 0x1000, kBase + 0x1000, 0x200, 0x300, 0x1000},
      {E::PT_DYNAMIC, E::PF_R | E::PF_W, 0x1100, kBase + 0x1100, kBase + 0x1100, 0x100, 0x100, 8},
  };
  for (int i = 0; i < 3; ++i) b.put(0x40 + i * sizeof(E::Phdr), ph[i]);

  // .text: _start calls local_fn; exported_fn returns 42; init function at +0x240.
  std::fill(b.buf.begin() + 0x200, b.buf.begin() + 0x250, uint8_t{0xCC});
  b.bytes(0x200, {0x55, 0xE8, 0x1A, 0x00, 0x00, 0x00, 0x5D, 0xC3});  // push rbp; call +0x1a; pop rbp; ret
  b.bytes(0x220, {0x31, 0xC0, 0xC3});                                // xor eax, eax; ret
  b.bytes(0x230, {0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3});              // mov eax, 42; ret
  b.bytes(0x240, {0xC3});                                            // ret (DT_INIT / init_array)

  // .dynsym
  const E::Sym dsyms[4] = {
      {},
      {s_exp, E::st_info(E::STB_GLOBAL, E::STT_FUNC), 0, 1, kBase + 0x230, 6},
      {s_puts, E::st_info(E::STB_GLOBAL, E::STT_FUNC), 0, 0, 0, 0},
      {s_data, E::st_info(E::STB_GLOBAL, E::STT_OBJECT), 0, 0, 0, 0},
  };
  for (int i = 0; i < 4; ++i) b.put(0x300 + i * sizeof(E::Sym), dsyms[i]);
  b.str(0x380, dynstr.data);

  // relocations
  const E::Rela rdyn[3] = {
      {kBase + 0x1010, E::r_info(0, E::R_X86_64_RELATIVE), static_cast<int64_t>(kBase + 0x240)},
      {kBase + 0x1020, E::r_info(3, E::R_X86_64_GLOB_DAT), 0},
      {kBase + 0x1028, E::r_info(1, E::R_X86_64_64), 0},
  };
  for (int i = 0; i < 3; ++i) b.put(0x400 + i * sizeof(E::Rela), rdyn[i]);
  b.put(0x460, E::Rela{kBase + 0x1018, E::r_info(2, E::R_X86_64_JUMP_SLOT), 0});

  // .dynamic
  const E::Dyn dyn[16] = {
      {E::DT_NEEDED, s_libc},
      {E::DT_NEEDED, s_libm},
      {E::DT_STRTAB, kBase + 0x380},
      {E::DT_STRSZ, dynstr.data.size()},
      {E::DT_SYMTAB, kBase + 0x300},
      {E::DT_SYMENT, sizeof(E::Sym)},
      {E::DT_RELA, kBase + 0x400},
      {E::DT_RELASZ, 3 * sizeof(E::Rela)},
      {E::DT_RELAENT, sizeof(E::Rela)},
      {E::DT_JMPREL, kBase + 0x460},
      {E::DT_PLTRELSZ, sizeof(E::Rela)},
      {E::DT_PLTREL, static_cast<uint64_t>(E::DT_RELA)},
      {E::DT_INIT, kBase + 0x240},
      {E::DT_INIT_ARRAY, kBase + 0x1010},
      {E::DT_INIT_ARRAYSZ, 8},
      {E::DT_NULL, 0},
  };
  for (int i = 0; i < 16; ++i) b.put(0x1100 + i * sizeof(E::Dyn), dyn[i]);

  // .symtab / .strtab
  const E::Sym syms[3] = {
      {},
      {s_start, E::st_info(E::STB_GLOBAL, E::STT_FUNC), 0, 1, kBase + 0x200, 8},
      {s_local, E::st_info(E::STB_LOCAL, E::STT_FUNC), 0, 1, kBase + 0x220, 3},
  };
  for (int i = 0; i < 3; ++i) b.put(0x1200 + i * sizeof(E::Sym), syms[i]);
  b.str(0x1260, strtab.data);

  // section headers
  const uint32_t n_text = shstr.add(".text"), n_dynsym = shstr.add(".dynsym"), n_dynstr = shstr.add(".dynstr"),
                 n_reladyn = shstr.add(".rela.dyn"), n_relaplt = shstr.add(".rela.plt"),
                 n_init = shstr.add(".init_array"), n_got = shstr.add(".got"), n_dyn = shstr.add(".dynamic"),
                 n_bss = shstr.add(".bss"), n_symtab = shstr.add(".symtab"), n_strtab = shstr.add(".strtab"),
                 n_shstr = shstr.add(".shstrtab");
  b.str(0x1280, shstr.data);
  const uint64_t A = E::SHF_ALLOC, W = E::SHF_WRITE, X = E::SHF_EXECINSTR;
  const E::Shdr sh[kNumSections] = {
      {},
      {n_text, E::SHT_PROGBITS, A | X, kBase + 0x200, 0x200, 0x50, 0, 0, 16, 0},
      {n_dynsym, E::SHT_DYNSYM, A, kBase + 0x300, 0x300, 4 * sizeof(E::Sym), 3, 1, 8, sizeof(E::Sym)},
      {n_dynstr, E::SHT_STRTAB, A, kBase + 0x380, 0x380, dynstr.data.size(), 0, 0, 1, 0},
      {n_reladyn, E::SHT_RELA, A, kBase + 0x400, 0x400, 3 * sizeof(E::Rela), 2, 0, 8, sizeof(E::Rela)},
      {n_relaplt, E::SHT_RELA, A, kBase + 0x460, 0x460, sizeof(E::Rela), 2, 0, 8, sizeof(E::Rela)},
      {n_init, E::SHT_INIT_ARRAY, A | W, kBase + 0x1010, 0x1010, 8, 0, 0, 8, 8},
      {n_got, E::SHT_PROGBITS, A | W, kBase + 0x1018, 0x1018, 24, 0, 0, 8, 8},
      {n_dyn, E::SHT_DYNAMIC, A | W, kBase + 0x1100, 0x1100, 0x100, 3, 0, 8, sizeof(E::Dyn)},
      {n_bss, E::SHT_NOBITS, A | W, kBase + 0x1200, 0x1200, 0x100, 0, 0, 16, 0},
      {n_symtab, E::SHT_SYMTAB, 0, 0, 0x1200, 3 * sizeof(E::Sym), 11, 2, 8, sizeof(E::Sym)},
      {n_strtab, E::SHT_STRTAB, 0, 0, 0x1260, strtab.data.size(), 0, 0, 1, 0},
      {n_shstr, E::SHT_STRTAB, 0, 0, 0x1280, shstr.data.size(), 0, 0, 1, 0},
  };
  for (int i = 0; i < kNumSections; ++i) b.put(kShOff + i * sizeof(E::Shdr), sh[i]);
  return b.buf;
}

const Symbol* find_sym(const Image& img, const std::string& n) {
  for (const auto& s : img.symbols)
    if (s.name == n) return &s;
  return nullptr;
}
const Import* find_import(const Image& img, const std::string& n) {
  for (const auto& i : img.imports)
    if (i.name == n) return &i;
  return nullptr;
}
const Section* find_section(const Image& img, const std::string& n) {
  for (const auto& s : img.sections)
    if (s.name == n) return &s;
  return nullptr;
}

uint64_t splitmix(uint64_t& s) {
  uint64_t z = (s += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

// Everything downstream of the parser must also survive whatever a damaged image produced.
void exercise(const Image& img) {
  CfgOptions o;
  o.max_functions = 64;
  o.max_insns_per_function = 2000;
  Program p = recover_cfg(img, o);
  (void)cfg_to_json(p, img).dump();
  (void)image_to_json(img).dump();
  HostFeatures host({"sse", "sse2"});
  (void)scan_program(img, p, host);
}

}  // namespace

VI_TEST(elf_synthetic_headers_and_layout) {
  auto r = parse_elf64(build_elf());
  VI_REQUIRE(r.has_value());
  const Image& img = *r;
  VI_CHECK(img.format == ImageFormat::Elf64);
  VI_CHECK_EQ(img.machine, std::string("x86-64"));
  VI_CHECK_EQ(img.type, std::string("dyn"));
  VI_CHECK(img.has_entry);
  VI_CHECK_EQ(img.entry, kBase + 0x200);
  VI_CHECK_EQ(img.image_base, kBase);
  VI_CHECK_EQ(img.segments.size(), size_t{3});
  VI_CHECK_EQ(img.sections.size(), size_t{kNumSections});
  VI_CHECK(img.warnings.empty());
  for (const auto& w : img.warnings) std::printf("    warning: %s\n", w.c_str());

  const Section* text = find_section(img, ".text");
  VI_REQUIRE(text);
  VI_CHECK_EQ(perms_string(text->perms), std::string("r-x"));
  VI_CHECK_EQ(text->file_offset, uint64_t{0x200});
  const Section* bss = find_section(img, ".bss");
  VI_REQUIRE(bss);
  VI_CHECK_EQ(bss->file_size, uint64_t{0});
  VI_CHECK_EQ(perms_string(bss->perms), std::string("rw-"));
  VI_CHECK(!find_section(img, ".symtab")->mapped);

  // Address space: text is executable, data is not, bss reads as zero, unmapped reads fail.
  VI_CHECK(img.is_executable(kBase + 0x230));
  VI_CHECK(!img.is_executable(kBase + 0x1010));
  VI_CHECK_EQ(img.read_value<uint32_t>(kBase + 0x1280).value_or(1), 0u);
  VI_CHECK(!img.read_value<uint8_t>(kBase + 0x1300).has_value());
  VI_CHECK_EQ(img.read_value<uint8_t>(kBase + 0x230).value_or(0), uint8_t{0xB8});
}

VI_TEST(elf_synthetic_dynamic_symbols_relocations) {
  auto r = parse_elf64(build_elf());
  VI_REQUIRE(r.has_value());
  const Image& img = *r;
  VI_REQUIRE(img.needed.size() == 2);
  VI_CHECK_EQ(img.needed[0], std::string("libc.so.6"));
  VI_CHECK_EQ(img.needed[1], std::string("libm.so.6"));

  const Symbol* start = find_sym(img, "_start");
  VI_REQUIRE(start);
  VI_CHECK(start->kind == SymbolKind::Function && start->defined && start->global && !start->dynamic);
  VI_CHECK_EQ(start->size, uint64_t{8});
  const Symbol* local = find_sym(img, "local_fn");
  VI_REQUIRE(local);
  VI_CHECK(!local->global);
  const Symbol* exp = find_sym(img, "exported_fn");
  VI_REQUIRE(exp);
  VI_CHECK(exp->dynamic && exp->defined);
  VI_CHECK(find_sym(img, "puts") && !find_sym(img, "puts")->defined);

  VI_REQUIRE(img.exports.size() == 1);
  VI_CHECK_EQ(img.exports[0].name, std::string("exported_fn"));
  VI_CHECK_EQ(img.exports[0].addr, kBase + 0x230);
  VI_CHECK_EQ(img.address_of("exported_fn").value_or(0), kBase + 0x230);

  const Import* puts = find_import(img, "puts");
  VI_REQUIRE(puts);
  VI_CHECK_EQ(puts->slot, kBase + 0x1018);
  const Import* data = find_import(img, "data_import");
  VI_REQUIRE(data);
  VI_CHECK_EQ(data->slot, kBase + 0x1020);
  VI_CHECK_EQ(img.imports.size(), size_t{2});  // R_X86_64_64 against a defined symbol is not an import

  VI_REQUIRE(img.relocations.size() == 4);
  int rel = 0, glob = 0, abs64 = 0, jslot = 0;
  for (const auto& R : img.relocations) {
    rel += R.type == E::R_X86_64_RELATIVE;
    glob += R.type == E::R_X86_64_GLOB_DAT;
    abs64 += R.type == E::R_X86_64_64;
    jslot += R.type == E::R_X86_64_JUMP_SLOT;
  }
  VI_CHECK(rel == 1 && glob == 1 && abs64 == 1 && jslot == 1);

  // init_array slot is 0 on disk; its value comes from the R_X86_64_RELATIVE addend.
  VI_REQUIRE(img.elf.init_array.size() == 1);
  VI_CHECK_EQ(img.elf.init_array[0], kBase + 0x240);
  VI_CHECK_EQ(img.elf.init, kBase + 0x240);

  auto has_hint = [&](uint64_t a, HintSource s) {
    return std::any_of(img.function_hints.begin(), img.function_hints.end(),
                       [&](const FunctionHint& h) { return h.addr == a && h.source == s; });
  };
  VI_CHECK(has_hint(kBase + 0x200, HintSource::Entry));
  VI_CHECK(has_hint(kBase + 0x200, HintSource::Symbol));
  VI_CHECK(has_hint(kBase + 0x220, HintSource::Symbol));
  VI_CHECK(has_hint(kBase + 0x230, HintSource::Export));
  VI_CHECK(has_hint(kBase + 0x240, HintSource::Init));
  VI_CHECK(has_hint(kBase + 0x240, HintSource::InitArray));
}

VI_TEST(elf_e_type_reported_numerically) {
  struct Case {
    uint16_t t;
    const char* s;
  } cases[] = {{E::ET_EXEC, "exec"},
               {E::ET_REL, "rel"},
               {0xFE10, "os-specific(0xfe10)"},
               {0xFE00, "os-specific(0xfe00)"},
               {0xFEFF, "os-specific(0xfeff)"},
               {0xFF05, "processor-specific(0xff05)"},
               {0x0007, "unknown(0x0007)"}};
  for (const auto& c : cases) {
    auto r = parse_elf64(build_elf(c.t));
    VI_REQUIRE(r.has_value());
    VI_CHECK_EQ(r->type, std::string(c.s));
    VI_CHECK_EQ(r->elf.e_type, c.t);
  }
}

VI_TEST(elf_cfg_over_synthetic_code) {
  auto r = parse_elf64(build_elf());
  VI_REQUIRE(r.has_value());
  Program p = recover_cfg(*r);
  const Function* start = p.function_at(kBase + 0x200);
  VI_REQUIRE(start);
  VI_CHECK_EQ(start->name, std::string("_start"));
  VI_REQUIRE(start->calls.size() == 1);
  VI_CHECK_EQ(start->calls[0].target, kBase + 0x220);
  VI_CHECK(start->errors.empty());
  VI_REQUIRE(start->blocks.size() == 1);
  VI_CHECK(start->blocks[0].term == Terminator::Ret);
  VI_CHECK_EQ(start->blocks[0].insns.size(), size_t{4});
  VI_CHECK(p.function_at(kBase + 0x220) != nullptr);  // call target became a function
  VI_CHECK(p.function_at(kBase + 0x230) != nullptr);  // export
  VI_CHECK(p.function_at(kBase + 0x240) != nullptr);  // DT_INIT
  auto ins = disassemble(*r, kBase + 0x200, 4);
  VI_REQUIRE(ins.size() == 4);
  VI_CHECK_EQ(ins[0].text, std::string("push rbp"));
  VI_CHECK(ins[1].flow == FlowKind::Call && ins[1].target == kBase + 0x220);
}

VI_TEST(elf_rejects_wrong_identity) {
  auto base = build_elf();
  VI_CHECK(!parse_elf64({}).has_value());
  VI_CHECK(!parse_image({1, 2, 3}).has_value());
  auto bad_magic = base;
  bad_magic[1] = 'X';
  VI_CHECK(!parse_elf64(bad_magic).has_value());
  auto cls32 = base;
  cls32[E::EI_CLASS] = 1;
  auto e1 = parse_elf64(cls32);
  VI_REQUIRE(!e1.has_value());
  VI_CHECK(e1.error().message.find("ELFCLASS64") != std::string::npos);
  auto be = base;
  be[E::EI_DATA] = 2;
  VI_CHECK(!parse_elf64(be).has_value());
  auto arm = base;
  const uint16_t em_aarch64 = 183;
  std::memcpy(arm.data() + offsetof(E::Ehdr, machine), &em_aarch64, 2);
  VI_CHECK(!parse_elf64(arm).has_value());
  // Program header table pointing past EOF.
  auto ph = base;
  const uint64_t far = 1ull << 40;
  std::memcpy(ph.data() + offsetof(E::Ehdr, phoff), &far, 8);
  VI_CHECK(!parse_elf64(ph).has_value());
  // PN_XNUM without a readable section 0.
  auto xn = base;
  const uint16_t pnx = E::PN_XNUM;
  std::memcpy(xn.data() + offsetof(E::Ehdr, phnum), &pnx, 2);
  std::memcpy(xn.data() + offsetof(E::Ehdr, shoff), &far, 8);
  VI_CHECK(!parse_elf64(xn).has_value());
}

VI_TEST(elf_damaged_optional_tables_become_warnings) {
  auto base = build_elf();
  // Section header table beyond EOF: still a valid executable view (segments), sections dropped.
  auto sh = base;
  const uint64_t far = 1ull << 40;
  std::memcpy(sh.data() + offsetof(E::Ehdr, shoff), &far, 8);
  auto r = parse_elf64(sh);
  VI_REQUIRE(r.has_value());
  VI_CHECK(r->sections.empty());
  VI_CHECK(!r->warnings.empty());
  VI_CHECK_EQ(r->exports.size(), size_t{1});  // dynamic info does not need section headers
  // DT_SYMENT corrupted -> dynamic symbols ignored with a warning, no crash.
  auto se = base;
  const E::Dyn bad{E::DT_SYMENT, 7};
  std::memcpy(se.data() + 0x1100 + 5 * sizeof(E::Dyn), &bad, sizeof bad);
  auto r2 = parse_elf64(se);
  VI_REQUIRE(r2.has_value());
  VI_CHECK(!r2->warnings.empty());
}

VI_TEST(elf_truncation_never_crashes) {
  const auto base = build_elf();
  size_t ok = 0, err = 0;
  for (size_t len = 0; len < base.size(); ++len) {
    std::vector<uint8_t> t(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(len));
    auto r = parse_image(std::move(t));
    if (r) {
      ++ok;
      exercise(*r);
    } else {
      ++err;
    }
    if (len < sizeof(E::Ehdr)) VI_CHECK(!r.has_value());
    if (len < 0x40 + 3 * sizeof(E::Phdr)) VI_CHECK(!r.has_value());  // program headers cut
  }
  std::printf("    truncations: %zu parsed (with warnings), %zu rejected\n", ok, err);
  VI_CHECK(ok > 0 && err > 0);
}

VI_TEST(elf_random_corruption_never_crashes) {
  const auto base = build_elf();
  uint64_t seed = 0x5EED0001;
  size_t ok = 0, err = 0, warned = 0;
  for (int it = 0; it < 4000; ++it) {
    auto t = base;
    const int flips = 1 + static_cast<int>(splitmix(seed) % 8);
    for (int f = 0; f < flips; ++f) {
      // Bias half of the mutations into the headers/tables where they matter most.
      const size_t region = (splitmix(seed) & 1) ? 0x500 : t.size();
      const size_t pos = static_cast<size_t>(splitmix(seed) % region);
      t[pos] = static_cast<uint8_t>(splitmix(seed));
    }
    if (it % 7 == 0) t.resize(static_cast<size_t>(splitmix(seed) % t.size()));
    auto r = parse_image(std::move(t));
    if (r) {
      ++ok;
      warned += !r->warnings.empty();
      exercise(*r);
    } else {
      ++err;
    }
  }
  std::printf("    corruptions: %zu parsed (%zu with warnings), %zu rejected\n", ok, warned, err);
  VI_CHECK(ok + err == 4000);
}
