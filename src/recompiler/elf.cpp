// ELF64 x86-64 little-endian loader -> vi::recomp::Image.
// Every table read is bounds-checked against the file; structurally broken headers produce an Error,
// damaged optional tables (sections, symbols, dynamic, relocations) produce warnings + partial data.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <optional>
#include <set>
#include <unordered_map>

#include "bytes.h"
#include "vi/recomp/elf_types.h"
#include "vi/recomp/image.h"

namespace vi::recomp {
namespace {

using detail::add_overflows;
using detail::ByteReader;
using detail::mul_overflows;

constexpr uint64_t kMaxTableEntries = 1ull << 22;  // sanity cap on any symbol/relocation table

std::string fmt(const char* f, unsigned long long a, unsigned long long b = 0) {
  char buf[256];
  std::snprintf(buf, sizeof buf, f, a, b);
  return buf;
}

std::string elf_type_string(uint16_t t) {
  switch (t) {
    case elf::ET_NONE: return "none";
    case elf::ET_REL: return "rel";
    case elf::ET_EXEC: return "exec";
    case elf::ET_DYN: return "dyn";
    case elf::ET_CORE: return "core";
    default: break;
  }
  // Reported numerically on purpose: values in these ranges are assigned per OS / per processor and we
  // do not attach vendor names we cannot verify.
  char buf[48];
  if (t >= elf::ET_LOOS && t <= elf::ET_HIOS) std::snprintf(buf, sizeof buf, "os-specific(0x%04x)", t);
  else if (t >= elf::ET_LOPROC) std::snprintf(buf, sizeof buf, "processor-specific(0x%04x)", t);
  else std::snprintf(buf, sizeof buf, "unknown(0x%04x)", t);
  return buf;
}

std::string pt_name(uint32_t t) {
  switch (t) {
    case elf::PT_NULL: return "NULL";
    case elf::PT_LOAD: return "LOAD";
    case elf::PT_DYNAMIC: return "DYNAMIC";
    case elf::PT_INTERP: return "INTERP";
    case elf::PT_NOTE: return "NOTE";
    case elf::PT_PHDR: return "PHDR";
    case elf::PT_TLS: return "TLS";
    case elf::PT_GNU_EH_FRAME: return "GNU_EH_FRAME";
    case elf::PT_GNU_STACK: return "GNU_STACK";
    case elf::PT_GNU_RELRO: return "GNU_RELRO";
    default: break;
  }
  char buf[32];
  std::snprintf(buf, sizeof buf, "0x%08x", t);
  return buf;
}

uint32_t seg_perms(uint32_t pf) {
  uint32_t p = 0;
  if (pf & elf::PF_R) p |= kPermR;
  if (pf & elf::PF_W) p |= kPermW;
  if (pf & elf::PF_X) p |= kPermX;
  return p;
}

SymbolKind kind_of(uint8_t type) {
  switch (type) {
    case elf::STT_FUNC:
    case elf::STT_GNU_IFUNC: return SymbolKind::Function;
    case elf::STT_OBJECT:
    case elf::STT_COMMON: return SymbolKind::Object;
    case elf::STT_TLS: return SymbolKind::Tls;
    case elf::STT_NOTYPE: return SymbolKind::Unknown;
    default: return SymbolKind::Other;
  }
}

struct DynTags {
  std::vector<uint64_t> needed;
  std::optional<uint64_t> strtab, strsz, symtab, syment, rela, relasz, relaent, jmprel, pltrelsz, pltrel, init,
      fini, init_array, init_arraysz, fini_array, fini_arraysz, preinit_array, preinit_arraysz, hash, soname;
  bool has_rel = false;
};

class ElfLoader {
 public:
  explicit ElfLoader(Image& img) : img_(img), r_(img.data) {}

  Result<Image> run() {
    elf::Ehdr eh{};
    if (!r_.read(0, eh)) return make_error("truncated ELF header (need 64 bytes)", 0);
    if (std::memcmp(eh.ident, "\x7f" "ELF", 4) != 0) return make_error("bad ELF magic", 0);
    if (eh.ident[elf::EI_CLASS] != elf::ELFCLASS64) return make_error("not an ELFCLASS64 file", elf::EI_CLASS);
    if (eh.ident[elf::EI_DATA] != elf::ELFDATA2LSB) return make_error("not a little-endian ELF file", elf::EI_DATA);
    if (eh.machine != elf::EM_X86_64)
      return make_error(fmt("e_machine %llu is not EM_X86_64 (62)", eh.machine), 18);
    if (eh.ident[elf::EI_VERSION] != elf::EV_CURRENT) warn("e_ident[EI_VERSION] is not EV_CURRENT");
    if (eh.ehsize < sizeof(elf::Ehdr)) warn("e_ehsize smaller than 64");

    img_.format = ImageFormat::Elf64;
    img_.machine = "x86-64";
    img_.elf.os_abi = eh.ident[elf::EI_OSABI];
    img_.elf.e_type = eh.type;
    img_.type = elf_type_string(eh.type);
    e_type_ = eh.type;

    // Section header 0 carries extended counts (PN_XNUM / shnum == 0 / SHN_XINDEX).
    elf::Shdr sh0{};
    const bool have_sh0 = eh.shoff != 0 && eh.shentsize >= sizeof(elf::Shdr) && r_.read(eh.shoff, sh0);
    uint64_t phnum = eh.phnum;
    if (phnum == elf::PN_XNUM) {
      if (!have_sh0) return make_error("e_phnum is PN_XNUM but section header 0 is unreadable", eh.shoff);
      phnum = sh0.info;
    }
    uint64_t shnum = eh.shnum;
    if (shnum == 0 && eh.shoff != 0 && have_sh0) shnum = sh0.size;
    uint64_t shstrndx = eh.shstrndx;
    if (shstrndx == elf::SHN_XINDEX) shstrndx = have_sh0 ? sh0.link : 0;

    if (auto e = load_program_headers(eh, phnum); !e) return std::unexpected(e.error());
    load_section_headers(eh, shnum, shstrndx);

    // Symbols from section headers (.symtab / .dynsym); ELF executables run fine without them.
    for (size_t i = 0; i < shdrs_.size(); ++i) {
      if (shdrs_[i].type == elf::SHT_SYMTAB) load_symtab_section(i, false);
      if (shdrs_[i].type == elf::SHT_DYNSYM) {
        load_symtab_section(i, true);
        dynsym_section_ = i;
      }
    }

    if (const elf::Phdr* dyn = find_phdr(elf::PT_DYNAMIC)) {
      img_.elf.has_dynamic = true;
      load_dynamic(*dyn);
    } else {
      load_section_relocations();
    }

    collect_function_hints(eh);
    return std::move(img_);
  }

 private:
  void warn(std::string s) {
    // Bounded: a hostile file must not be able to make us accumulate unbounded diagnostics.
    if (img_.warnings.size() < 256) img_.warnings.push_back(std::move(s));
    else if (img_.warnings.size() == 256) img_.warnings.push_back("further warnings suppressed");
  }

  const elf::Phdr* find_phdr(uint32_t type) const {
    for (const auto& p : phdrs_)
      if (p.type == type) return &p;
    return nullptr;
  }

  Result<void> load_program_headers(const elf::Ehdr& eh, uint64_t phnum) {
    if (phnum == 0) return {};
    if (eh.phentsize < sizeof(elf::Phdr)) return make_error("e_phentsize smaller than sizeof(Elf64_Phdr)", 54);
    if (mul_overflows(phnum, eh.phentsize) || !r_.in_bounds(eh.phoff, phnum * eh.phentsize))
      return make_error("program header table out of bounds", eh.phoff);
    uint64_t lowest = UINT64_MAX;
    for (uint64_t i = 0; i < phnum; ++i) {
      elf::Phdr ph{};
      r_.read(eh.phoff + i * eh.phentsize, ph);
      phdrs_.push_back(ph);
      if (add_overflows(ph.vaddr, ph.memsz)) return make_error(fmt("segment %llu address range overflows", i), ph.vaddr);
      Segment s;
      s.type = ph.type;
      s.vaddr = ph.vaddr;
      s.vsize = ph.memsz;
      s.file_offset = ph.offset;
      s.file_size = ph.filesz;
      s.perms = seg_perms(ph.flags);
      s.align = ph.align;
      s.name = pt_name(ph.type);
      s.loadable = ph.type == elf::PT_LOAD && ph.memsz != 0;
      if (s.loadable) {
        if (s.file_size > s.vsize) {
          warn(fmt("PT_LOAD %llu: p_filesz > p_memsz; clamped", i));
          s.file_size = s.vsize;
        }
        if (s.file_offset > r_.size()) {
          warn(fmt("PT_LOAD %llu: p_offset 0x%llx beyond end of file", i, s.file_offset));
          s.file_size = 0;
        } else if (s.file_size > r_.size() - s.file_offset) {
          warn(fmt("PT_LOAD %llu: file data truncated (0x%llx bytes missing)", i,
                   s.file_size - (r_.size() - s.file_offset)));
          s.file_size = r_.size() - s.file_offset;
        }
        lowest = std::min(lowest, s.vaddr);
      }
      if (ph.type == elf::PT_INTERP) {
        if (auto str = r_.cstr(ph.offset, static_cast<size_t>(std::min<uint64_t>(ph.filesz, 4096))))
          img_.elf.interp = std::string(*str);
        else
          warn("PT_INTERP string unreadable");
      }
      img_.segments.push_back(std::move(s));
    }
    img_.image_base = lowest == UINT64_MAX ? 0 : lowest;
    return {};
  }

  void load_section_headers(const elf::Ehdr& eh, uint64_t shnum, uint64_t shstrndx) {
    if (eh.shoff == 0 || shnum == 0) return;
    if (eh.shentsize < sizeof(elf::Shdr)) {
      warn("e_shentsize smaller than sizeof(Elf64_Shdr); sections ignored");
      return;
    }
    if (shnum > kMaxTableEntries || mul_overflows(shnum, eh.shentsize) ||
        !r_.in_bounds(eh.shoff, shnum * eh.shentsize)) {
      warn("section header table out of bounds; sections ignored");
      return;
    }
    shdrs_.resize(static_cast<size_t>(shnum));
    for (uint64_t i = 0; i < shnum; ++i) r_.read(eh.shoff + i * eh.shentsize, shdrs_[i]);

    ByteReader shstr;
    if (shstrndx != 0 && shstrndx < shdrs_.size()) {
      const auto& s = shdrs_[shstrndx];
      auto bytes = r_.sub(s.offset, s.size);
      if (bytes.empty() && s.size) warn("section name string table out of bounds");
      shstr = ByteReader(bytes);
    }
    for (size_t i = 0; i < shdrs_.size(); ++i) {
      const auto& sh = shdrs_[i];
      Section sec;
      if (auto n = shstr.cstr(sh.name, 256)) sec.name = std::string(*n);
      sec.vaddr = sh.addr;
      sec.vsize = sh.size;
      sec.file_offset = sh.offset;
      sec.file_size = sh.type == elf::SHT_NOBITS ? 0 : sh.size;
      if (sec.file_size) {
        if (sh.offset > r_.size()) {
          warn(fmt("section %llu: offset 0x%llx beyond end of file", i, sh.offset));
          sec.file_size = 0;
        } else if (sec.file_size > r_.size() - sh.offset) {
          warn(fmt("section %llu: data truncated", i));
          sec.file_size = r_.size() - sh.offset;
        }
      }
      if (sh.flags & elf::SHF_ALLOC) sec.perms |= kPermR;
      if (sh.flags & elf::SHF_WRITE) sec.perms |= kPermW;
      if (sh.flags & elf::SHF_EXECINSTR) sec.perms |= kPermX;
      sec.raw_type = sh.type;
      sec.raw_flags = sh.flags;
      sec.mapped = (sh.flags & elf::SHF_ALLOC) && sh.type != elf::SHT_NULL && e_type_ != elf::ET_REL;
      img_.sections.push_back(std::move(sec));
    }
  }

  void load_symtab_section(size_t idx, bool dynamic) {
    const auto& sh = shdrs_[idx];
    if (sh.entsize != sizeof(elf::Sym)) {
      warn(fmt("symbol table section %llu has sh_entsize %llu (expected 24); skipped", idx, sh.entsize));
      return;
    }
    if (sh.link >= shdrs_.size()) {
      warn(fmt("symbol table section %llu: sh_link %llu invalid; skipped", idx, sh.link));
      return;
    }
    const auto& strsh = shdrs_[sh.link];
    ByteReader strtab(r_.sub(strsh.offset, strsh.size));
    if (strtab.size() == 0 && strsh.size) warn(fmt("string table section %llu out of bounds", sh.link));
    uint64_t avail = sh.offset <= r_.size() ? r_.size() - sh.offset : 0;
    uint64_t count = std::min(sh.size, avail) / sizeof(elf::Sym);
    if (sh.size / sizeof(elf::Sym) > count) warn(fmt("symbol table section %llu truncated", idx));
    count = std::min(count, kMaxTableEntries);
    for (uint64_t i = 1; i < count; ++i) {
      elf::Sym s{};
      r_.read(sh.offset + i * sizeof(elf::Sym), s);
      add_symbol(s, strtab.cstr(s.name, 1024).value_or(std::string_view{}), dynamic);
    }
  }

  void add_symbol(const elf::Sym& s, std::string_view name, bool dynamic) {
    const uint8_t type = elf::st_type(s.info);
    if (type == elf::STT_SECTION || type == elf::STT_FILE || name.empty()) return;
    Symbol sym;
    sym.name = std::string(name);
    sym.addr = s.value;
    sym.size = s.size;
    sym.kind = kind_of(type);
    const uint8_t bind = elf::st_bind(s.info);
    sym.global = bind == elf::STB_GLOBAL || bind == elf::STB_WEAK;
    sym.defined = s.shndx != elf::SHN_UNDEF;
    sym.dynamic = dynamic;
    img_.symbols.push_back(std::move(sym));
  }

  // ---- PT_DYNAMIC -------------------------------------------------------------------------
  std::optional<elf::Sym> read_dynsym(uint32_t idx) const {
    if (!dyn_.symtab) return std::nullopt;
    const uint64_t off = static_cast<uint64_t>(idx) * sizeof(elf::Sym);
    if (add_overflows(*dyn_.symtab, off)) return std::nullopt;
    return img_.read_value<elf::Sym>(*dyn_.symtab + off);
  }

  std::string dynstr(uint64_t off) const {
    if (!dyn_.strtab) return {};
    auto bytes = img_.file_bytes_at(*dyn_.strtab);
    if (dyn_.strsz && bytes.size() > *dyn_.strsz) bytes = bytes.first(static_cast<size_t>(*dyn_.strsz));
    ByteReader r(bytes);
    return std::string(r.cstr(off, 1024).value_or(std::string_view{}));
  }

  void load_dynamic(const elf::Phdr& ph) {
    uint64_t avail = ph.offset <= r_.size() ? r_.size() - ph.offset : 0;
    const uint64_t size = std::min(ph.filesz, avail);
    if (size < ph.filesz) warn("PT_DYNAMIC truncated");
    const uint64_t n = std::min<uint64_t>(size / sizeof(elf::Dyn), 1u << 16);
    bool terminated = false;
    for (uint64_t i = 0; i < n; ++i) {
      elf::Dyn d{};
      r_.read(ph.offset + i * sizeof(elf::Dyn), d);
      switch (d.tag) {
        case elf::DT_NULL: terminated = true; break;
        case elf::DT_NEEDED: dyn_.needed.push_back(d.val); break;
        case elf::DT_STRTAB: dyn_.strtab = d.val; break;
        case elf::DT_STRSZ: dyn_.strsz = d.val; break;
        case elf::DT_SYMTAB: dyn_.symtab = d.val; break;
        case elf::DT_SYMENT: dyn_.syment = d.val; break;
        case elf::DT_RELA: dyn_.rela = d.val; break;
        case elf::DT_RELASZ: dyn_.relasz = d.val; break;
        case elf::DT_RELAENT: dyn_.relaent = d.val; break;
        case elf::DT_JMPREL: dyn_.jmprel = d.val; break;
        case elf::DT_PLTRELSZ: dyn_.pltrelsz = d.val; break;
        case elf::DT_PLTREL: dyn_.pltrel = d.val; break;
        case elf::DT_INIT: dyn_.init = d.val; break;
        case elf::DT_FINI: dyn_.fini = d.val; break;
        case elf::DT_INIT_ARRAY: dyn_.init_array = d.val; break;
        case elf::DT_INIT_ARRAYSZ: dyn_.init_arraysz = d.val; break;
        case elf::DT_FINI_ARRAY: dyn_.fini_array = d.val; break;
        case elf::DT_FINI_ARRAYSZ: dyn_.fini_arraysz = d.val; break;
        case elf::DT_PREINIT_ARRAY: dyn_.preinit_array = d.val; break;
        case elf::DT_PREINIT_ARRAYSZ: dyn_.preinit_arraysz = d.val; break;
        case elf::DT_HASH: dyn_.hash = d.val; break;
        case elf::DT_SONAME: dyn_.soname = d.val; break;
        case elf::DT_REL: dyn_.has_rel = true; break;
        default: break;
      }
      if (terminated) break;
    }
    if (!terminated) warn("PT_DYNAMIC not terminated by DT_NULL");
    if (dyn_.syment && *dyn_.syment != sizeof(elf::Sym)) {
      warn("DT_SYMENT is not 24; dynamic symbols ignored");
      dyn_.symtab.reset();
    }
    if (dyn_.relaent && *dyn_.relaent != sizeof(elf::Rela)) {
      warn("DT_RELAENT is not 24; DT_RELA ignored");
      dyn_.rela.reset();
    }
    if (dyn_.has_rel) warn("DT_REL present (REL-format relocations are not used on x86-64; ignored)");
    if (dyn_.strtab && img_.file_bytes_at(*dyn_.strtab).empty()) warn("DT_STRTAB not file-backed");

    for (uint64_t off : dyn_.needed) {
      std::string s = dynstr(off);
      if (s.empty()) warn("unreadable DT_NEEDED string");
      else img_.needed.push_back(std::move(s));
    }
    if (dyn_.soname) img_.elf.soname = dynstr(*dyn_.soname);

    uint32_t max_sym = 0;
    if (dyn_.rela && dyn_.relasz) parse_rela_table(*dyn_.rela, *dyn_.relasz, "DT_RELA", max_sym);
    if (dyn_.jmprel && dyn_.pltrelsz) {
      if (dyn_.pltrel && *dyn_.pltrel != elf::DT_RELA) warn("DT_PLTREL is not DT_RELA; PLT relocations ignored");
      else parse_rela_table(*dyn_.jmprel, *dyn_.pltrelsz, "DT_JMPREL", max_sym);
    }

    // Number of dynamic symbols: .dynsym section size, else DT_HASH nchain, else highest index used.
    uint64_t nsyms = 0;
    if (dynsym_section_ && dyn_.symtab && shdrs_[*dynsym_section_].addr == *dyn_.symtab) {
      nsyms = shdrs_[*dynsym_section_].size / sizeof(elf::Sym);
    } else if (dyn_.hash) {
      if (auto nchain = img_.read_value<uint32_t>(*dyn_.hash + 4)) nsyms = *nchain;
    }
    if (nsyms == 0) nsyms = static_cast<uint64_t>(max_sym) + 1;
    // File-backed bound (see parse_rela_table): symbols in a zero-filled tail carry no information.
    nsyms = std::min({nsyms, kMaxTableEntries,
                      dyn_.symtab ? static_cast<uint64_t>(img_.file_bytes_at(*dyn_.symtab).size()) / sizeof(elf::Sym) : 0});
    const bool add_to_symbols = !dynsym_section_.has_value();
    for (uint32_t i = 1; i < nsyms; ++i) {
      auto s = read_dynsym(i);
      if (!s) {
        warn("dynamic symbol table truncated");
        break;
      }
      std::string name = dynstr(s->name);
      if (add_to_symbols) add_symbol(*s, name, true);
      const uint8_t bind = elf::st_bind(s->info), type = elf::st_type(s->info);
      if (s->shndx != elf::SHN_UNDEF && !name.empty() && (bind == elf::STB_GLOBAL || bind == elf::STB_WEAK) &&
          (type == elf::STT_FUNC || type == elf::STT_GNU_IFUNC || type == elf::STT_OBJECT || type == elf::STT_TLS ||
           type == elf::STT_NOTYPE)) {
        Export e;
        e.name = std::move(name);
        e.ordinal = i;
        e.addr = s->value;
        img_.exports.push_back(std::move(e));
      }
    }

    if (dyn_.init) img_.elf.init = *dyn_.init;
    if (dyn_.fini) img_.elf.fini = *dyn_.fini;
    read_ptr_array(dyn_.init_array, dyn_.init_arraysz, "DT_INIT_ARRAY", img_.elf.init_array);
    read_ptr_array(dyn_.fini_array, dyn_.fini_arraysz, "DT_FINI_ARRAY", img_.elf.fini_array);
    read_ptr_array(dyn_.preinit_array, dyn_.preinit_arraysz, "DT_PREINIT_ARRAY", img_.elf.preinit_array);
  }

  void parse_rela_table(uint64_t va, uint64_t size, const char* what, uint32_t& max_sym) {
    if (size % sizeof(elf::Rela)) warn(std::string(what) + " size is not a multiple of 24");
    // Bounded by FILE-backed bytes, not the mapped extent: a tiny file with a huge p_memsz would otherwise
    // make us materialize millions of all-zero relocations from the zero-filled tail (memory/CPU bomb).
    const uint64_t backed = img_.file_bytes_at(va).size() / sizeof(elf::Rela);
    if (size / sizeof(elf::Rela) > backed) warn(std::string(what) + " table extends beyond file-backed data; truncated");
    const uint64_t n = std::min<uint64_t>({size / sizeof(elf::Rela), kMaxTableEntries, backed});
    std::set<std::pair<std::string, uint64_t>> seen_imports;
    for (uint64_t i = 0; i < n; ++i) {
      elf::Rela rel{};
      if (add_overflows(va, i * sizeof(elf::Rela)) || !img_.read(va + i * sizeof(elf::Rela), &rel, sizeof rel)) {
        warn(std::string(what) + " table truncated or unmapped");
        break;
      }
      Relocation R;
      R.addr = rel.offset;
      R.type = elf::r_type(rel.info);
      R.addend = rel.addend;
      const uint32_t si = elf::r_sym(rel.info);
      std::optional<elf::Sym> sym;
      if (si != 0) {
        max_sym = std::max(max_sym, si);
        sym = read_dynsym(si);
        if (sym) R.symbol = dynstr(sym->name);
      }
      if (sym && sym->shndx == elf::SHN_UNDEF && !R.symbol.empty() &&
          (R.type == elf::R_X86_64_GLOB_DAT || R.type == elf::R_X86_64_JUMP_SLOT || R.type == elf::R_X86_64_64)) {
        if (seen_imports.emplace(R.symbol, R.addr).second) {
          Import im;
          im.name = R.symbol;
          im.slot = R.addr;
          img_.imports.push_back(std::move(im));
        }
      }
      reloc_index_[R.addr] = img_.relocations.size();
      img_.relocations.push_back(std::move(R));
    }
  }

  // DT_*_ARRAY slots in PIE/DSOs are usually 0 on disk and filled by R_X86_64_RELATIVE relocations.
  void read_ptr_array(const std::optional<uint64_t>& va, const std::optional<uint64_t>& sz, const char* what,
                      std::vector<uint64_t>& out) {
    if (!va || !sz) return;
    const uint64_t n = std::min<uint64_t>(*sz / 8, 4096);
    for (uint64_t i = 0; i < n; ++i) {
      const uint64_t slot = *va + i * 8;
      uint64_t value = 0;
      auto it = reloc_index_.find(slot);
      if (it != reloc_index_.end()) {
        const auto& R = img_.relocations[it->second];
        if (R.type == elf::R_X86_64_RELATIVE) value = static_cast<uint64_t>(R.addend);
        else if (R.type == elf::R_X86_64_64 && !R.symbol.empty()) {
          auto a = img_.address_of(R.symbol);
          value = a ? *a + static_cast<uint64_t>(R.addend) : 0;
        }
      } else if (auto v = img_.read_value<uint64_t>(slot)) {
        value = *v;
      } else {
        warn(std::string(what) + " unreadable");
        return;
      }
      if (value != 0 && value != ~0ull) out.push_back(value);
    }
  }

  // Objects without PT_DYNAMIC (ET_REL, static executables): SHT_RELA sections.
  void load_section_relocations() {
    for (size_t i = 0; i < shdrs_.size(); ++i) {
      const auto& sh = shdrs_[i];
      if (sh.type != elf::SHT_RELA) continue;
      if (sh.entsize != sizeof(elf::Rela)) {
        warn(fmt("SHT_RELA section %llu has bad sh_entsize; skipped", i));
        continue;
      }
      ByteReader strtab;
      std::optional<elf::Shdr> symsh;
      if (sh.link < shdrs_.size()) {
        symsh = shdrs_[sh.link];
        if (symsh->link < shdrs_.size()) strtab = ByteReader(r_.sub(shdrs_[symsh->link].offset, shdrs_[symsh->link].size));
      }
      const uint64_t base = (e_type_ == elf::ET_REL && sh.info < shdrs_.size()) ? shdrs_[sh.info].addr : 0;
      uint64_t avail = sh.offset <= r_.size() ? r_.size() - sh.offset : 0;
      const uint64_t n = std::min<uint64_t>(std::min(sh.size, avail) / sizeof(elf::Rela), kMaxTableEntries);
      for (uint64_t k = 0; k < n; ++k) {
        elf::Rela rel{};
        r_.read(sh.offset + k * sizeof(elf::Rela), rel);
        Relocation R;
        R.addr = base + rel.offset;
        R.type = elf::r_type(rel.info);
        R.addend = rel.addend;
        const uint32_t si = elf::r_sym(rel.info);
        if (si && symsh && symsh->entsize == sizeof(elf::Sym)) {
          elf::Sym s{};
          if (!mul_overflows(si, sizeof(elf::Sym)) && si * sizeof(elf::Sym) < symsh->size &&
              r_.read(symsh->offset + static_cast<uint64_t>(si) * sizeof(elf::Sym), s))
            R.symbol = std::string(strtab.cstr(s.name, 1024).value_or(std::string_view{}));
        }
        img_.relocations.push_back(std::move(R));
      }
    }
  }

  void collect_function_hints(const elf::Ehdr& eh) {
    auto& hints = img_.function_hints;
    std::set<std::pair<uint64_t, int>> seen;
    auto add = [&](uint64_t a, HintSource src, uint64_t size, std::string name) {
      if (a == 0 || !seen.emplace(a, static_cast<int>(src)).second) return;
      hints.push_back({a, size, src, std::move(name)});
    };
    if (eh.entry != 0) {
      img_.entry = eh.entry;
      img_.has_entry = true;
      add(eh.entry, HintSource::Entry, 0, "entry");
    }
    for (const auto& s : img_.symbols)
      if (s.defined && s.kind == SymbolKind::Function) add(s.addr, HintSource::Symbol, s.size, s.name);
    for (const auto& e : img_.exports)
      if (e.addr && img_.is_executable(e.addr)) add(e.addr, HintSource::Export, 0, e.name);
    if (img_.elf.init) add(img_.elf.init, HintSource::Init, 0, "DT_INIT");
    if (img_.elf.fini) add(img_.elf.fini, HintSource::Fini, 0, "DT_FINI");
    for (auto a : img_.elf.init_array) add(a, HintSource::InitArray, 0, {});
    for (auto a : img_.elf.fini_array) add(a, HintSource::FiniArray, 0, {});
    for (auto a : img_.elf.preinit_array) add(a, HintSource::PreinitArray, 0, {});
  }

  Image& img_;
  ByteReader r_;
  uint16_t e_type_ = 0;
  std::vector<elf::Phdr> phdrs_;
  std::vector<elf::Shdr> shdrs_;
  std::optional<size_t> dynsym_section_;
  DynTags dyn_;
  std::unordered_map<uint64_t, size_t> reloc_index_;
};

}  // namespace

Result<Image> parse_elf64(std::vector<uint8_t> bytes) {
  Image img;
  img.data = std::move(bytes);
  ElfLoader loader(img);
  return loader.run();
}

}  // namespace vi::recomp
