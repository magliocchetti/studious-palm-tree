// AMDGPU code-object reader (see vi/gpu_xlat/code_object.h for sources and the contract).
// ELF64 structure layouts are vi_recomp's (vi/recomp/elf_types.h, System V gABI), used read-only.
#include "vi/gpu_xlat/code_object.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <new>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "vi/gpu_xlat/msgpack.h"
#include "vi/recomp/elf_types.h"

namespace vi::gpu_xlat::code_object {
namespace {

namespace elf = vi::recomp::elf;

// e_ident / header field offsets (System V gABI ELF64 header; vi::recomp::elf::Ehdr is the same layout).
constexpr size_t kOffType = 16, kOffMachine = 18, kOffShoff = 40, kOffShentsize = 58;
static_assert(offsetof(elf::Ehdr, type) == kOffType && offsetof(elf::Ehdr, machine) == kOffMachine &&
              offsetof(elf::Ehdr, shoff) == kOffShoff && offsetof(elf::Ehdr, shentsize) == kOffShentsize);

// kernel_descriptor_t byte offsets (code_object.h sources).
constexpr size_t kKdGroup = 0, kKdPrivate = 4, kKdKernarg = 8, kKdEntry = 16, kKdRsrc3 = 44, kKdRsrc1 = 48,
                 kKdRsrc2 = 52, kKdProperties = 56;

std::unexpected<Error> fail(std::string message, uint64_t offset) {
  return std::unexpected(Error{std::move(message), offset});
}

template <class T>
T load(std::span<const uint8_t> img, uint64_t off) {
  T v{};
  std::memcpy(&v, img.data() + off, sizeof(T));
  return v;
}

bool fits(uint64_t off, uint64_t size, uint64_t total) { return off <= total && size <= total - off; }

std::string hex(uint64_t v) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
  return buf;
}

// A string-table section with the positions of its NUL bytes, so every name lookup is O(log n) and the whole
// table is scanned once. (A per-lookup scan is O(symbols x table size): a few MiB of symbols all pointing into one
// long unterminated run would make parsing effectively hang.)
class StringTable {
 public:
  static std::expected<StringTable, Error> make(std::span<const uint8_t> img, const elf::Shdr& sh) {
    if (sh.size > UINT32_MAX) return fail("string table larger than 4 GiB", sh.offset);
    StringTable t;
    t.offset_ = sh.offset;
    t.bytes_ = img.subspan(static_cast<size_t>(sh.offset), static_cast<size_t>(sh.size));
    const uint8_t* const base = t.bytes_.data();
    const uint8_t* p = base;
    const uint8_t* const end = base + t.bytes_.size();
    while (p < end) {
      const void* nul = std::memchr(p, 0, static_cast<size_t>(end - p));
      if (nul == nullptr) break;
      const uint8_t* q = static_cast<const uint8_t*>(nul);
      t.nuls_.push_back(static_cast<uint32_t>(q - base));
      p = q + 1;
    }
    return t;
  }

  // NUL-terminated string at `off`, entirely inside the section; a view into the image (no copy).
  std::expected<std::string_view, Error> at(uint64_t off, const char* what) const {
    if (off >= bytes_.size()) {
      return fail(std::string(what) + ": name offset " + hex(off) + " outside the string table", offset_);
    }
    const auto it = std::lower_bound(nuls_.begin(), nuls_.end(), static_cast<uint32_t>(off));
    if (it == nuls_.end()) {
      return fail(std::string(what) + ": name is not NUL-terminated inside the string table", offset_ + off);
    }
    return std::string_view(reinterpret_cast<const char*>(bytes_.data() + off), *it - off);
  }

 private:
  std::span<const uint8_t> bytes_;
  uint64_t offset_ = 0;
  std::vector<uint32_t> nuls_;
};

struct Sym {
  std::string_view name;  // into the image
  elf::Sym raw;
  uint32_t index;
};

// Bytes the parser copies out of the image (section names, .text, kernel names and code). A valid code object never
// needs more than a small multiple of its own size; aliased descriptors / overlapping functions / tail-shared names
// in a crafted file could otherwise turn a few hundred KiB into many GiB of copies (std::bad_alloc).
class CopyBudget {
 public:
  explicit CopyBudget(uint64_t image_size) : left_(4 * image_size + (uint64_t{64} << 10)) {}
  std::expected<void, Error> charge(uint64_t bytes, uint64_t offset) {
    if (bytes > left_) {
      return fail("the object expands beyond 4x its size when copied (aliased kernel descriptors, overlapping "
                  "functions or shared names)", offset);
    }
    left_ -= bytes;
    return {};
  }

 private:
  uint64_t left_;
};

// File offset of [value, value + size) in section `shndx` (section-relative for ET_REL, vaddr for ET_DYN).
std::expected<uint64_t, Error> symbol_file_offset(const CodeObject& co, const std::vector<elf::Shdr>& shdrs,
                                                  const Sym& s, uint64_t size) {
  const std::string name(s.name);
  const uint16_t shndx = s.raw.shndx;
  if (shndx == elf::SHN_UNDEF || shndx >= elf::SHN_LORESERVE || shndx >= shdrs.size()) {
    return fail("symbol " + name + " has no section", 0);
  }
  const elf::Shdr& sh = shdrs[shndx];
  if (sh.type == elf::SHT_NOBITS || sh.type == elf::SHT_NULL) {
    return fail("symbol " + name + " lies in a section without file data", 0);
  }
  const uint64_t rel = co.e_type == elf::ET_REL ? s.raw.value : s.raw.value - sh.addr;
  if (co.e_type != elf::ET_REL && s.raw.value < sh.addr) {
    return fail("symbol " + name + " lies before its section", sh.offset);
  }
  if (!fits(rel, size, sh.size)) return fail("symbol " + name + " overflows its section", sh.offset);
  return sh.offset + rel;
}

KernelDescriptor decode_kd(std::span<const uint8_t> img, uint64_t off) {
  KernelDescriptor kd;
  kd.group_segment_fixed_size = load<uint32_t>(img, off + kKdGroup);
  kd.private_segment_fixed_size = load<uint32_t>(img, off + kKdPrivate);
  kd.kernarg_size = load<uint32_t>(img, off + kKdKernarg);
  kd.kernel_code_entry_byte_offset = load<int64_t>(img, off + kKdEntry);
  kd.compute_pgm_rsrc3 = load<uint32_t>(img, off + kKdRsrc3);
  kd.compute_pgm_rsrc1 = load<uint32_t>(img, off + kKdRsrc1);
  kd.compute_pgm_rsrc2 = load<uint32_t>(img, off + kKdRsrc2);
  kd.kernel_code_properties = load<uint16_t>(img, off + kKdProperties);
  const uint16_t p = kd.kernel_code_properties;
  kd.enable_sgpr_private_segment_buffer = ((p >> 0) & 1u) != 0;
  kd.enable_sgpr_dispatch_ptr = ((p >> 1) & 1u) != 0;
  kd.enable_sgpr_queue_ptr = ((p >> 2) & 1u) != 0;
  kd.enable_sgpr_kernarg_segment_ptr = ((p >> 3) & 1u) != 0;
  kd.enable_sgpr_dispatch_id = ((p >> 4) & 1u) != 0;
  kd.enable_sgpr_flat_scratch_init = ((p >> 5) & 1u) != 0;
  kd.enable_sgpr_private_segment_size = ((p >> 6) & 1u) != 0;
  kd.enable_wavefront_size32 = ((p >> 10) & 1u) != 0;  // descriptor bit 458
  kd.uses_dynamic_stack = ((p >> 11) & 1u) != 0;       // descriptor bit 459
  kd.float_denorm_mode_32 = static_cast<uint8_t>((kd.compute_pgm_rsrc1 >> 16) & 3u);
  return kd;
}

std::expected<void, Error> parse_notes(std::span<const uint8_t> img, const elf::Shdr& sh, const Options& opt,
                                       CodeObject& co) {
  uint64_t p = sh.offset;
  const uint64_t end = sh.offset + sh.size;
  while (p < end) {
    if (end - p < 12) return fail("note header overflows its section", p);
    const uint32_t namesz = load<uint32_t>(img, p);
    const uint32_t descsz = load<uint32_t>(img, p + 4);
    const uint32_t type = load<uint32_t>(img, p + 8);
    const uint64_t name_off = p + 12;
    const uint64_t name_padded = (uint64_t{namesz} + 3) & ~uint64_t{3};
    const uint64_t desc_padded = (uint64_t{descsz} + 3) & ~uint64_t{3};
    if (name_padded > end - name_off) return fail("note name overflows its section", p);
    const uint64_t desc_off = name_off + name_padded;
    if (desc_padded > end - desc_off) return fail("note descriptor overflows its section", p);
    const std::string_view owner(reinterpret_cast<const char*>(img.data() + name_off), namesz);
    if (type == kNtAmdgpuMetadata && owner == std::string_view("AMDGPU\0", 7)) {
      if (!co.metadata.is_null()) return fail("more than one NT_AMDGPU_METADATA note", p);
      msgpack::Options mo;
      mo.max_depth = opt.max_metadata_depth;
      auto m = msgpack::parse(img.subspan(desc_off, descsz), mo);
      if (!m) return fail("NT_AMDGPU_METADATA: " + m.error().message, desc_off + m.error().offset);
      if (!m->is_object()) return fail("NT_AMDGPU_METADATA is not a map", desc_off);
      co.metadata = std::move(*m);
    }
    p = desc_off + desc_padded;
  }
  return {};
}

struct SectionOffsetHash {
  size_t operator()(const std::pair<uint32_t, uint64_t>& k) const noexcept {
    return std::hash<uint64_t>{}(k.second * 0x9E3779B97F4A7C15ull ^ k.first);
  }
};

std::expected<CodeObject, Error> parse_impl(std::span<const uint8_t> img, const Options& opt) {
  if (img.size() < sizeof(elf::Ehdr)) return fail("truncated ELF header (" + std::to_string(img.size()) + " bytes)", 0);
  const elf::Ehdr eh = load<elf::Ehdr>(img, 0);
  if (std::memcmp(eh.ident, "\x7f" "ELF", 4) != 0) return fail("not an ELF file (bad magic)", 0);
  if (eh.ident[elf::EI_CLASS] != elf::ELFCLASS64) return fail("not ELFCLASS64", elf::EI_CLASS);
  if (eh.ident[elf::EI_DATA] != elf::ELFDATA2LSB) return fail("not little-endian", elf::EI_DATA);
  if (eh.machine != kEmAmdgpu) return fail("e_machine " + std::to_string(eh.machine) + " is not EM_AMDGPU (224)", kOffMachine);
  if (eh.type != elf::ET_REL && eh.type != elf::ET_DYN) {
    return fail("e_type " + std::to_string(eh.type) + " is neither ET_REL nor ET_DYN", kOffType);
  }
  CodeObject co;
  co.e_type = eh.type;
  co.e_flags = eh.flags;
  co.os_abi = eh.ident[elf::EI_OSABI];
  co.abi_version = eh.ident[elf::EI_OSABI + 1];  // EI_ABIVERSION = 8 (gABI e_ident layout)
  CopyBudget budget(img.size());

  // ---- section table
  if (eh.shnum == 0) return fail("no section header table", kOffShoff);
  if (eh.shentsize != sizeof(elf::Shdr)) return fail("e_shentsize " + std::to_string(eh.shentsize) + " != 64", kOffShentsize);
  if (eh.shnum > opt.max_sections) return fail("too many sections (" + std::to_string(eh.shnum) + ")", kOffShoff);
  if (!fits(eh.shoff, uint64_t{eh.shnum} * sizeof(elf::Shdr), img.size())) {
    return fail("section header table overflows the image", eh.shoff);
  }
  std::vector<elf::Shdr> shdrs(eh.shnum);
  for (size_t i = 0; i < eh.shnum; ++i) {
    shdrs[i] = load<elf::Shdr>(img, eh.shoff + i * sizeof(elf::Shdr));
    const elf::Shdr& s = shdrs[i];
    if (s.type != elf::SHT_NOBITS && s.type != elf::SHT_NULL && !fits(s.offset, s.size, img.size())) {
      return fail("section " + std::to_string(i) + " data overflows the image", eh.shoff + i * sizeof(elf::Shdr));
    }
  }
  if (eh.shstrndx >= eh.shnum || shdrs[eh.shstrndx].type != elf::SHT_STRTAB) {
    return fail("e_shstrndx does not name a string table", offsetof(elf::Ehdr, shstrndx));
  }
  auto shstr = StringTable::make(img, shdrs[eh.shstrndx]);
  if (!shstr) return std::unexpected(shstr.error());
  for (size_t i = 0; i < shdrs.size(); ++i) {
    const elf::Shdr& s = shdrs[i];
    std::string_view name;
    if (i != 0) {
      auto n = shstr->at(s.name, "section");
      if (!n) return std::unexpected(n.error());
      name = *n;
    }
    if (auto b = budget.charge(name.size(), eh.shoff + i * sizeof(elf::Shdr)); !b) return std::unexpected(b.error());
    co.sections.push_back(Section{std::string(name), s.type, s.flags, s.addr, s.offset, s.size, s.link, s.info});
  }

  // ---- symbols (.symtab, else .dynsym); names are views into the image
  int symtab = -1;
  for (size_t i = 0; i < shdrs.size(); ++i) {
    if (shdrs[i].type == elf::SHT_SYMTAB) symtab = static_cast<int>(i);
  }
  if (symtab < 0) {
    for (size_t i = 0; i < shdrs.size(); ++i) {
      if (shdrs[i].type == elf::SHT_DYNSYM) symtab = static_cast<int>(i);
    }
  }
  std::vector<Sym> syms;
  if (symtab >= 0) {
    const elf::Shdr& st = shdrs[static_cast<size_t>(symtab)];
    if (st.entsize != sizeof(elf::Sym) || st.size % sizeof(elf::Sym) != 0) {
      return fail("symbol table entry size is not 24", st.offset);
    }
    if (st.size / sizeof(elf::Sym) > opt.max_symbols) return fail("too many symbols", st.offset);
    if (st.link >= shdrs.size() || shdrs[st.link].type != elf::SHT_STRTAB) {
      return fail("symbol table sh_link does not name a string table", st.offset);
    }
    auto strtab = StringTable::make(img, shdrs[st.link]);
    if (!strtab) return std::unexpected(strtab.error());
    syms.reserve(static_cast<size_t>(st.size / sizeof(elf::Sym)));
    for (uint64_t k = 0; k < st.size / sizeof(elf::Sym); ++k) {
      const elf::Sym raw = load<elf::Sym>(img, st.offset + k * sizeof(elf::Sym));
      auto name = strtab->at(raw.name, "symbol");
      if (!name) return std::unexpected(name.error());
      syms.push_back(Sym{*name, raw, static_cast<uint32_t>(k)});
    }
  }

  // ---- .text
  for (size_t i = 0; i < shdrs.size(); ++i) {
    if (co.sections[i].name == ".text" && shdrs[i].type == elf::SHT_PROGBITS) {
      if (auto b = budget.charge(shdrs[i].size, shdrs[i].offset); !b) return std::unexpected(b.error());
      co.text_offset = shdrs[i].offset;
      co.text.assign(img.begin() + static_cast<std::ptrdiff_t>(shdrs[i].offset),
                     img.begin() + static_cast<std::ptrdiff_t>(shdrs[i].offset + shdrs[i].size));
    }
  }

  // ---- ET_REL: index the RELA records of the symbol table by (target section, r_offset), first record wins, so
  // every kernel finds its entry relocation in O(1) instead of rescanning all relocations (quadratic otherwise).
  std::unordered_map<std::pair<uint32_t, uint64_t>, uint64_t, SectionOffsetHash> rela_at;
  if (co.e_type == elf::ET_REL && symtab >= 0) {
    for (const elf::Shdr& rs : shdrs) {
      // r_sym indexes the symbol table named by sh_link: only relocations against the table read above apply.
      if (rs.type != elf::SHT_RELA || rs.link != static_cast<uint32_t>(symtab)) continue;
      if (rs.entsize != sizeof(elf::Rela) || rs.size % sizeof(elf::Rela) != 0) {
        return fail("relocation section entry size is not 24", rs.offset);
      }
      for (uint64_t r = 0; r < rs.size / sizeof(elf::Rela); ++r) {
        const uint64_t roff = rs.offset + r * sizeof(elf::Rela);
        rela_at.emplace(std::pair<uint32_t, uint64_t>{rs.info, load<elf::Rela>(img, roff).offset}, roff);
      }
    }
  }

  // ---- kernels: "<name>.kd" STT_OBJECT descriptors + their STT_FUNC entry symbols
  std::unordered_map<std::string_view, const Sym*> funcs;
  for (const Sym& f : syms) {
    if (elf::st_type(f.raw.info) == elf::STT_FUNC) funcs[f.name] = &f;
  }
  for (const Sym& s : syms) {
    if (elf::st_type(s.raw.info) != elf::STT_OBJECT || s.name.size() <= 3 ||
        s.name.compare(s.name.size() - 3, 3, ".kd") != 0) {
      continue;
    }
    const std::string kd_name(s.name);
    if (s.raw.size != kKernelDescriptorSize) return fail("kernel descriptor " + kd_name + " is not 64 bytes", 0);
    auto kd_off = symbol_file_offset(co, shdrs, s, kKernelDescriptorSize);
    if (!kd_off) return std::unexpected(kd_off.error());
    const std::string_view fn_name = s.name.substr(0, s.name.size() - 3);
    const auto fit = funcs.find(fn_name);
    const Sym* fn = fit != funcs.end() ? fit->second : nullptr;
    if (fn == nullptr) return fail("no STT_FUNC symbol for kernel descriptor " + kd_name, *kd_off);
    auto code_off = symbol_file_offset(co, shdrs, *fn, fn->raw.size);
    if (!code_off) return std::unexpected(code_off.error());
    if (auto b = budget.charge(fn->raw.size + s.name.size() + fn_name.size(), *kd_off); !b) {
      return std::unexpected(b.error());
    }
    Kernel k;
    k.kd_symbol = kd_name;
    k.name = std::string(fn_name);
    k.kd_offset = *kd_off;
    k.kd = decode_kd(img, *kd_off);
    k.code_offset = *code_off;
    k.code_vaddr = fn->raw.value;
    k.code_size = fn->raw.size;
    k.code.assign(img.begin() + static_cast<std::ptrdiff_t>(*code_off),
                  img.begin() + static_cast<std::ptrdiff_t>(*code_off + fn->raw.size));

    if (co.e_type == elf::ET_REL) {
      // The entry offset is a relocation (type 5, S + A - P; see code_object.h) at descriptor + 16 against the kernel.
      const auto rit = rela_at.find(std::pair<uint32_t, uint64_t>{s.raw.shndx, s.raw.value + kKdEntry});
      if (rit == rela_at.end()) {
        return fail("no relocation for KERNEL_CODE_ENTRY_BYTE_OFFSET of " + kd_name, *kd_off + kKdEntry);
      }
      const uint64_t roff = rit->second;
      const elf::Rela rel = load<elf::Rela>(img, roff);
      if (elf::r_type(rel.info) != kRelocAmdgpuRel64) {
        return fail("kernel entry relocation of " + kd_name + " is not R_AMDGPU_REL64", roff);
      }
      if (elf::r_sym(rel.info) != fn->index) {
        return fail("kernel entry relocation of " + kd_name + " does not target " + k.name, roff);
      }
      // S + A - P with P = descriptor + 16: the entry is the symbol itself exactly when A == 16.
      if (rel.addend != static_cast<int64_t>(kKdEntry)) {
        return fail("kernel entry relocation of " + kd_name + " has addend " + std::to_string(rel.addend) +
                        " (the entry would not be the STT_FUNC symbol)", roff);
      }
    } else {
      const uint64_t kd_vaddr = s.raw.value;
      const uint64_t entry = kd_vaddr + static_cast<uint64_t>(k.kd.kernel_code_entry_byte_offset);
      if (entry != fn->raw.value) {
        return fail("KERNEL_CODE_ENTRY_BYTE_OFFSET of " + kd_name + " points to " + hex(entry) + ", but " + k.name +
                        " is at " + hex(fn->raw.value), *kd_off + kKdEntry);
      }
    }
    co.kernels.push_back(std::move(k));
  }

  // ---- notes
  for (const elf::Shdr& sh : shdrs) {
    if (sh.type != elf::SHT_NOTE) continue;
    auto r = parse_notes(img, sh, opt, co);
    if (!r) return std::unexpected(r.error());
  }
  return co;
}

std::expected<std::vector<KernelMetadata>, Error> kernel_metadata_impl(const CodeObject& co) {
  const json::Value* ks = co.metadata.find("amdhsa.kernels");
  if (ks == nullptr || ks->as_array() == nullptr) return fail("metadata has no amdhsa.kernels array", 0);
  auto str = [](const json::Value& o, std::string_view key) {
    const json::Value* v = o.find(key);
    return v != nullptr && v->as_string() != nullptr ? *v->as_string() : std::string();
  };
  auto num = [](const json::Value& o, std::string_view key) -> uint64_t {
    const json::Value* v = o.find(key);
    return v != nullptr ? v->as_uint64().value_or(0) : 0;
  };
  std::vector<KernelMetadata> out;
  for (const json::Value& k : *ks->as_array()) {
    if (!k.is_object()) return fail("amdhsa.kernels entry is not a map", 0);
    KernelMetadata m;
    m.name = str(k, ".name");
    m.symbol = str(k, ".symbol");
    m.kernarg_segment_size = num(k, ".kernarg_segment_size");
    m.kernarg_segment_align = num(k, ".kernarg_segment_align");
    m.group_segment_fixed_size = num(k, ".group_segment_fixed_size");
    m.private_segment_fixed_size = num(k, ".private_segment_fixed_size");
    m.wavefront_size = num(k, ".wavefront_size");
    m.sgpr_count = num(k, ".sgpr_count");
    m.vgpr_count = num(k, ".vgpr_count");
    m.max_flat_workgroup_size = num(k, ".max_flat_workgroup_size");
    if (const json::Value* args = k.find(".args"); args != nullptr && args->as_array() != nullptr) {
      for (const json::Value& a : *args->as_array()) {
        if (!a.is_object()) return fail("kernel argument is not a map", 0);
        m.args.push_back(KernelArg{str(a, ".name"), str(a, ".value_kind"), str(a, ".address_space"),
                                   num(a, ".offset"), num(a, ".size")});
      }
    }
    out.push_back(std::move(m));
  }
  return out;
}

}  // namespace

// Public entry points: the contract is "nothing throws". Every size that drives an allocation is bounded by the
// image (CopyBudget, MessagePack limits), so std::bad_alloc only remains possible under real memory pressure; it is
// reported as an error rather than escaping.
std::expected<CodeObject, Error> parse(std::span<const uint8_t> image, const Options& options) {
  try {
    return parse_impl(image, options);
  } catch (const std::bad_alloc&) {
    return fail("out of memory while parsing the code object", 0);
  }
}

std::expected<std::vector<KernelMetadata>, Error> kernel_metadata(const CodeObject& co) {
  try {
    return kernel_metadata_impl(co);
  } catch (const std::bad_alloc&) {
    return fail("out of memory while reading the metadata", 0);
  }
}

}  // namespace vi::gpu_xlat::code_object
