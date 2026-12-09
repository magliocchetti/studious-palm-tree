// PE32+ (x64) loader -> vi::recomp::Image.
// Uses the Windows SDK's winnt.h structure definitions, but every structure is memcpy'd out of a
// bounds-checked view (never dereferenced in place). Damaged headers -> Error; damaged directories
// -> warnings + partial data.
#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <set>

#include "bytes.h"
#include "vi/recomp/image.h"

namespace vi::recomp {
namespace {

using detail::add_overflows;
using detail::ByteReader;

std::string fmt(const char* f, unsigned long long a = 0, unsigned long long b = 0) {
  char buf[256];
  std::snprintf(buf, sizeof buf, f, a, b);
  return buf;
}

constexpr uint32_t kPeHeaderSegType = 0x50450000;  // pseudo segment type for the mapped PE header

class PeLoader {
 public:
  explicit PeLoader(Image& img) : img_(img), r_(img.data) {}

  Result<Image> run() {
    IMAGE_DOS_HEADER dos{};
    if (!r_.read(0, dos)) return make_error("truncated DOS header", 0);
    if (dos.e_magic != IMAGE_DOS_SIGNATURE) return make_error("bad DOS signature (expected 'MZ')", 0);
    if (dos.e_lfanew < 0) return make_error("negative e_lfanew", offsetof(IMAGE_DOS_HEADER, e_lfanew));
    const uint64_t nt = static_cast<uint64_t>(dos.e_lfanew);
    DWORD sig = 0;
    if (!r_.read(nt, sig)) return make_error("e_lfanew points outside the file", nt);
    if (sig != IMAGE_NT_SIGNATURE) return make_error("bad NT signature (expected 'PE\\0\\0')", nt);
    IMAGE_FILE_HEADER fh{};
    if (!r_.read(nt + 4, fh)) return make_error("truncated COFF file header", nt + 4);
    if (fh.Machine != IMAGE_FILE_MACHINE_AMD64)
      return make_error(fmt("COFF machine 0x%llx is not AMD64 (0x8664)", fh.Machine), nt + 4);

    const uint64_t opt_off = nt + 4 + sizeof(IMAGE_FILE_HEADER);
    const uint64_t opt_min = offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory);
    if (fh.SizeOfOptionalHeader < opt_min)
      return make_error("SizeOfOptionalHeader too small for PE32+", opt_off);
    WORD magic = 0;
    if (!r_.read(opt_off, magic)) return make_error("truncated optional header", opt_off);
    if (magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
      return make_error(fmt("optional header magic 0x%llx is not PE32+ (0x20b)", magic), opt_off);
    IMAGE_OPTIONAL_HEADER64 oh{};
    const uint64_t opt_copy = std::min<uint64_t>(fh.SizeOfOptionalHeader, sizeof oh);
    auto opt_bytes = r_.sub(opt_off, opt_copy);
    if (opt_bytes.empty()) return make_error("truncated optional header", opt_off);
    std::memcpy(&oh, opt_bytes.data(), opt_bytes.size());
    const uint32_t ndirs = static_cast<uint32_t>(std::min<uint64_t>(
        {oh.NumberOfRvaAndSizes, IMAGE_NUMBEROF_DIRECTORY_ENTRIES, (fh.SizeOfOptionalHeader - opt_min) / 8}));

    img_.format = ImageFormat::Pe64;
    img_.machine = "x86-64";
    img_.type = (fh.Characteristics & IMAGE_FILE_DLL) ? "dll" : "exe";
    img_.image_base = oh.ImageBase;
    img_.pe.timestamp = fh.TimeDateStamp;
    img_.pe.characteristics = fh.Characteristics;
    img_.pe.subsystem = oh.Subsystem;
    img_.pe.dll_characteristics = oh.DllCharacteristics;
    img_.pe.size_of_image = oh.SizeOfImage;
    img_.pe.size_of_headers = oh.SizeOfHeaders;
    img_.pe.section_alignment = oh.SectionAlignment;
    img_.pe.file_alignment = oh.FileAlignment;
    base_ = oh.ImageBase;
    if (add_overflows(base_, oh.SizeOfImage)) return make_error("ImageBase + SizeOfImage overflows", opt_off);

    // Header pseudo-segment (the loader maps SizeOfHeaders bytes at ImageBase, read-only).
    {
      Segment h;
      h.type = kPeHeaderSegType;
      h.name = "HEADER";
      h.vaddr = base_;
      h.vsize = std::max<uint64_t>(oh.SizeOfHeaders, 1);
      h.file_offset = 0;
      h.file_size = std::min<uint64_t>(oh.SizeOfHeaders, r_.size());
      h.perms = kPermR;
      h.loadable = true;
      img_.segments.push_back(std::move(h));
    }

    const uint64_t sec_off = opt_off + fh.SizeOfOptionalHeader;
    const uint64_t nsec = fh.NumberOfSections;
    if (!r_.in_bounds(sec_off, nsec * sizeof(IMAGE_SECTION_HEADER)))
      return make_error("section table out of bounds", sec_off);
    for (uint64_t i = 0; i < nsec; ++i) {
      IMAGE_SECTION_HEADER sh{};
      r_.read(sec_off + i * sizeof sh, sh);
      add_section(sh, i);
    }

    for (uint32_t d = 0; d < ndirs; ++d) dirs_[d] = oh.DataDirectory[d];

    if (oh.AddressOfEntryPoint) {
      img_.entry = base_ + oh.AddressOfEntryPoint;
      img_.has_entry = true;
      add_hint(img_.entry, HintSource::Entry, 0, "entry");
    }
    parse_exports();
    parse_imports();
    parse_delay_imports();
    parse_base_relocs();
    parse_tls();
    parse_pdata();
    parse_load_config();
    return std::move(img_);
  }

 private:
  void warn(std::string s) {
    // Bounded: a hostile file must not be able to make us accumulate unbounded diagnostics.
    if (img_.warnings.size() < 256) img_.warnings.push_back(std::move(s));
    else if (img_.warnings.size() == 256) img_.warnings.push_back("further warnings suppressed");
  }

  // Entries of `elem` bytes that fit between rva and the end of its mapped segment.
  uint64_t fit(uint64_t rva, uint64_t elem) const {
    return add_overflows(base_, rva) ? 0 : img_.mapped_extent(base_ + rva) / elem;
  }

  void add_hint(uint64_t va, HintSource src, uint64_t size, std::string name) {
    if (!va || !hint_seen_.emplace(va, static_cast<int>(src)).second) return;
    img_.function_hints.push_back({va, size, src, std::move(name)});
  }

  void add_section(const IMAGE_SECTION_HEADER& sh, uint64_t idx) {
    Section s;
    char name[9] = {};
    std::memcpy(name, sh.Name, 8);
    s.name = name;
    s.vaddr = base_ + sh.VirtualAddress;
    s.vsize = sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData;
    s.file_offset = sh.PointerToRawData;
    s.file_size = sh.PointerToRawData ? std::min<uint64_t>(sh.SizeOfRawData, s.vsize) : 0;
    if (s.file_size) {
      if (s.file_offset > r_.size()) {
        warn(fmt("section %llu: PointerToRawData beyond end of file", idx));
        s.file_size = 0;
      } else if (s.file_size > r_.size() - s.file_offset) {
        warn(fmt("section %llu: raw data truncated", idx));
        s.file_size = r_.size() - s.file_offset;
      }
    }
    if (sh.Characteristics & IMAGE_SCN_MEM_READ) s.perms |= kPermR;
    if (sh.Characteristics & IMAGE_SCN_MEM_WRITE) s.perms |= kPermW;
    if (sh.Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_CNT_CODE)) s.perms |= kPermX;
    s.raw_flags = sh.Characteristics;
    s.mapped = true;
    if (static_cast<uint64_t>(sh.VirtualAddress) + s.vsize > img_.pe.size_of_image)
      warn(fmt("section %llu extends beyond SizeOfImage", idx));

    Segment g;
    g.type = 1;
    g.name = s.name;
    g.vaddr = s.vaddr;
    g.vsize = s.vsize;
    g.file_offset = s.file_offset;
    g.file_size = s.file_size;
    g.perms = s.perms;
    g.align = img_.pe.section_alignment;
    g.loadable = s.vsize != 0;
    img_.segments.push_back(std::move(g));
    img_.sections.push_back(std::move(s));
  }

  template <class T>
  bool read_rva(uint64_t rva, T& out) const {
    return !add_overflows(base_, rva) && img_.read(base_ + rva, &out, sizeof(T));
  }
  std::optional<std::string> str_rva(uint64_t rva, size_t max = 512) const {
    if (add_overflows(base_, rva)) return std::nullopt;
    return img_.read_cstr(base_ + rva, max);
  }
  const IMAGE_DATA_DIRECTORY& dir(int i) const { return dirs_[i]; }

  void parse_exports() {
    const auto& d = dir(IMAGE_DIRECTORY_ENTRY_EXPORT);
    if (!d.VirtualAddress || !d.Size) return;
    IMAGE_EXPORT_DIRECTORY ed{};
    if (!read_rva(d.VirtualAddress, ed)) {
      warn("export directory unreadable");
      return;
    }
    if (ed.NumberOfFunctions > (1u << 20) || ed.NumberOfNames > (1u << 20)) {
      warn("export directory counts implausible; ignored");
      return;
    }
    const uint64_t nfuncs = std::min<uint64_t>(ed.NumberOfFunctions, fit(ed.AddressOfFunctions, 4));
    const uint64_t nnames = std::min<uint64_t>({ed.NumberOfNames, fit(ed.AddressOfNames, 4), fit(ed.AddressOfNameOrdinals, 2)});
    if (nfuncs < ed.NumberOfFunctions || nnames < ed.NumberOfNames) warn("export tables extend beyond mapped memory; truncated");
    std::vector<uint32_t> funcs(static_cast<size_t>(nfuncs));
    for (uint32_t i = 0; i < nfuncs; ++i) {
      if (!read_rva(static_cast<uint64_t>(ed.AddressOfFunctions) + 4ull * i, funcs[i])) {
        warn("export address table truncated");
        funcs.resize(i);
        break;
      }
    }
    std::vector<std::string> names(funcs.size());
    for (uint32_t i = 0; i < nnames; ++i) {
      DWORD name_rva = 0;
      WORD ord_idx = 0;
      if (!read_rva(static_cast<uint64_t>(ed.AddressOfNames) + 4ull * i, name_rva) ||
          !read_rva(static_cast<uint64_t>(ed.AddressOfNameOrdinals) + 2ull * i, ord_idx)) {
        warn("export name table truncated");
        break;
      }
      if (ord_idx >= names.size()) {
        warn("export name ordinal out of range");
        continue;
      }
      if (auto n = str_rva(name_rva)) names[ord_idx] = std::move(*n);
      else warn("unreadable export name");
    }
    const uint64_t dir_lo = d.VirtualAddress, dir_hi = static_cast<uint64_t>(d.VirtualAddress) + d.Size;
    for (size_t i = 0; i < funcs.size(); ++i) {
      if (!funcs[i]) continue;
      Export e;
      e.name = names[i];
      e.ordinal = ed.Base + static_cast<uint32_t>(i);
      if (funcs[i] >= dir_lo && funcs[i] < dir_hi) {
        e.forwarder = str_rva(funcs[i]).value_or("<unreadable forwarder>");
      } else {
        e.addr = base_ + funcs[i];
        if (img_.is_executable(e.addr)) add_hint(e.addr, HintSource::Export, 0, e.name);
      }
      img_.exports.push_back(std::move(e));
    }
  }

  // Reads one INT/IAT thunk array. `slot_base` is the IAT VA the loader writes.
  void read_thunks(uint64_t int_rva, uint64_t iat_rva, const std::string& lib, bool delay) {
    const uint64_t count = std::min<uint64_t>({65536, fit(int_rva, 8), thunk_budget_});
    for (uint64_t k = 0; k < count; ++k, --thunk_budget_) {
      ULONGLONG thunk = 0;
      if (!read_rva(int_rva + 8 * k, thunk)) {
        warn("import thunk array truncated (" + lib + ")");
        return;
      }
      if (!thunk) return;
      Import im;
      im.library = lib;
      im.delay_load = delay;
      im.slot = base_ + iat_rva + 8 * k;
      if (thunk & IMAGE_ORDINAL_FLAG64) {
        im.by_ordinal = true;
        im.ordinal = static_cast<uint16_t>(thunk & 0xFFFF);
      } else {
        const uint64_t hn = thunk & 0x7FFFFFFFull;  // Hint/Name RVA (bits 30..0)
        WORD hint = 0;
        if (read_rva(hn, hint)) im.hint = hint;
        auto n = str_rva(hn + 2);
        if (!n) {
          warn("unreadable import name (" + lib + ")");
          continue;
        }
        im.name = std::move(*n);
      }
      img_.imports.push_back(std::move(im));
    }
    warn("import thunk array not terminated (" + lib + ")");
  }

  void parse_imports() {
    const auto& d = dir(IMAGE_DIRECTORY_ENTRY_IMPORT);
    if (!d.VirtualAddress || !d.Size) return;
    for (uint64_t i = 0; i < 4096; ++i) {
      IMAGE_IMPORT_DESCRIPTOR id{};
      if (!read_rva(static_cast<uint64_t>(d.VirtualAddress) + i * sizeof id, id)) {
        warn("import directory truncated");
        return;
      }
      if (!id.Name && !id.FirstThunk && !id.OriginalFirstThunk) return;  // terminator
      std::string lib = str_rva(id.Name).value_or("");
      if (lib.empty()) {
        warn("unreadable import DLL name");
        continue;
      }
      img_.needed.push_back(lib);
      const uint64_t int_rva = id.OriginalFirstThunk ? id.OriginalFirstThunk : id.FirstThunk;
      read_thunks(int_rva, id.FirstThunk, lib, false);
    }
    warn("import directory not terminated");
  }

  void parse_delay_imports() {
    const auto& d = dir(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT);
    if (!d.VirtualAddress || !d.Size) return;
    for (uint64_t i = 0; i < 4096; ++i) {
      IMAGE_DELAYLOAD_DESCRIPTOR dd{};
      if (!read_rva(static_cast<uint64_t>(d.VirtualAddress) + i * sizeof dd, dd)) {
        warn("delay-import directory truncated");
        return;
      }
      if (!dd.DllNameRVA) return;
      ++img_.pe.delay_import_descriptors;
      // Version-1 descriptors (RvaBased == 0) hold VAs instead of RVAs.
      const bool rva_based = (dd.Attributes.AllAttributes & 1u) != 0;
      auto to_rva = [&](uint64_t v) -> uint64_t { return rva_based ? v : (v >= base_ ? v - base_ : 0); };
      std::string lib = str_rva(to_rva(dd.DllNameRVA)).value_or("");
      if (lib.empty()) {
        warn("unreadable delay-import DLL name");
        continue;
      }
      img_.needed.push_back(lib);
      read_thunks(to_rva(dd.ImportNameTableRVA), to_rva(dd.ImportAddressTableRVA), lib, true);
    }
  }

  void parse_base_relocs() {
    const auto& d = dir(IMAGE_DIRECTORY_ENTRY_BASERELOC);
    if (!d.VirtualAddress || !d.Size) return;
    uint64_t off = 0;
    // Bounded by FILE-backed bytes (like .pdata): a SizeOfBlock reaching into a huge zero-filled VirtualSize
    // tail would otherwise walk ~2^31 all-zero (ABSOLUTE) entries for a tiny file (~25 s of CPU measured).
    // Zero-filled bytes can only hold padding / the terminating zero block, so nothing is lost.
    const uint64_t backed =
        add_overflows(base_, d.VirtualAddress) ? 0 : img_.file_bytes_at(base_ + d.VirtualAddress).size();
    if (d.Size > backed) warn("base relocation directory extends beyond file-backed data; truncated");
    const uint64_t size = std::min<uint64_t>(d.Size, backed);
    while (off + sizeof(IMAGE_BASE_RELOCATION) <= size) {
      IMAGE_BASE_RELOCATION b{};
      if (!read_rva(static_cast<uint64_t>(d.VirtualAddress) + off, b)) {
        warn("base relocation block unreadable");
        return;
      }
      if (b.SizeOfBlock < sizeof b || b.SizeOfBlock > size - off) {
        if (b.SizeOfBlock != 0) warn("base relocation block has invalid SizeOfBlock");
        return;
      }
      ++img_.pe.base_reloc_blocks;
      const uint64_t n = (b.SizeOfBlock - sizeof b) / 2;
      for (uint64_t k = 0; k < n; ++k) {
        WORD e = 0;
        if (!read_rva(static_cast<uint64_t>(d.VirtualAddress) + off + sizeof b + 2 * k, e)) {
          warn("base relocation entries truncated");
          return;
        }
        const uint32_t type = e >> 12;
        if (type == IMAGE_REL_BASED_ABSOLUTE) continue;  // padding
        Relocation R;
        R.addr = base_ + b.VirtualAddress + (e & 0x0FFFu);
        R.type = type;
        img_.relocations.push_back(R);
      }
      off += b.SizeOfBlock;
    }
  }

  void parse_tls() {
    const auto& d = dir(IMAGE_DIRECTORY_ENTRY_TLS);
    if (!d.VirtualAddress || !d.Size) return;
    IMAGE_TLS_DIRECTORY64 t{};
    if (!read_rva(d.VirtualAddress, t)) {
      warn("TLS directory unreadable");
      return;
    }
    if (!t.AddressOfCallBacks) return;
    for (uint64_t k = 0; k < 4096; ++k) {
      auto cb = img_.read_value<uint64_t>(t.AddressOfCallBacks + 8 * k);
      if (!cb) {
        warn("TLS callback array unreadable");
        return;
      }
      if (!*cb) return;
      img_.tls_callbacks.push_back(*cb);
      add_hint(*cb, HintSource::TlsCallback, 0, {});
    }
  }

  void parse_pdata() {
    const auto& d = dir(IMAGE_DIRECTORY_ENTRY_EXCEPTION);
    if (!d.VirtualAddress || !d.Size) return;
    // Bounded by FILE-backed bytes: a directory Size reaching into a huge zero-filled VirtualSize tail would
    // otherwise cost ~357M iterations over all-zero records (seconds of CPU for a tiny file).
    const uint64_t backed = add_overflows(base_, d.VirtualAddress) ? 0 : img_.file_bytes_at(base_ + d.VirtualAddress).size();
    if (d.Size > backed) warn("exception directory (.pdata) extends beyond file-backed data; truncated");
    const uint64_t n = std::min<uint64_t>(d.Size, backed) / sizeof(RUNTIME_FUNCTION);
    for (uint64_t i = 0; i < n; ++i) {
      RUNTIME_FUNCTION rf{};
      if (!read_rva(static_cast<uint64_t>(d.VirtualAddress) + i * sizeof rf, rf)) {
        warn("exception directory (.pdata) truncated");
        return;
      }
      if (!rf.BeginAddress && !rf.EndAddress) continue;
      ++img_.pe.pdata_entries;
      if (rf.EndAddress <= rf.BeginAddress) {
        warn("RUNTIME_FUNCTION with EndAddress <= BeginAddress");
        continue;
      }
      // Chained / indirect entries describe fragments of a parent function (e.g. split cold code),
      // not function starts.
      bool fragment = (rf.UnwindData & RUNTIME_FUNCTION_INDIRECT) != 0;
      if (!fragment) {
        BYTE ver_flags = 0;
        if (read_rva(rf.UnwindData, ver_flags) && ((ver_flags >> 3) & UNW_FLAG_CHAININFO)) fragment = true;
      }
      if (fragment) {
        ++img_.pe.pdata_chained;
        continue;
      }
      add_hint(base_ + rf.BeginAddress, HintSource::Pdata, rf.EndAddress - rf.BeginAddress, {});
    }
  }

  void parse_load_config() {
    const auto& d = dir(IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG);
    if (!d.VirtualAddress || !d.Size) return;
    DWORD size = 0;
    if (!read_rva(d.VirtualAddress, size)) {
      warn("load config directory unreadable");
      return;
    }
    IMAGE_LOAD_CONFIG_DIRECTORY64 lc{};
    const uint64_t take = std::min<uint64_t>(size, sizeof lc);
    if (take < sizeof(DWORD) || add_overflows(base_, d.VirtualAddress) || !img_.read(base_ + d.VirtualAddress, &lc, take)) {
      warn("load config directory truncated");
      return;
    }
    img_.pe.has_load_config = true;
    img_.pe.load_config_size = size;
    auto has = [&](size_t field_end) { return take >= field_end; };
    if (has(offsetof(IMAGE_LOAD_CONFIG_DIRECTORY64, SecurityCookie) + 8)) img_.pe.security_cookie = lc.SecurityCookie;
    if (has(offsetof(IMAGE_LOAD_CONFIG_DIRECTORY64, GuardFlags) + 4)) {
      img_.pe.guard_cf_function_count = lc.GuardCFFunctionCount;
      img_.pe.guard_flags = lc.GuardFlags;
      // Guard CF function table: RVA entries + (GuardFlags stride) extra metadata bytes each.
      const uint64_t stride = 4 + ((lc.GuardFlags & IMAGE_GUARD_CF_FUNCTION_TABLE_SIZE_MASK) >>
                                   IMAGE_GUARD_CF_FUNCTION_TABLE_SIZE_SHIFT);
      const uint64_t gcount = lc.GuardCFFunctionTable
                                  ? std::min<uint64_t>(lc.GuardCFFunctionCount, img_.mapped_extent(lc.GuardCFFunctionTable) / stride)
                                  : 0;
      if (gcount && gcount < (1u << 22)) {
        for (uint64_t k = 0; k < gcount; ++k) {
          auto rva = img_.read_value<uint32_t>(lc.GuardCFFunctionTable + k * stride);
          if (!rva) {
            warn("Guard CF function table truncated");
            break;
          }
          const uint64_t va = base_ + *rva;
          if (img_.is_executable(va)) add_hint(va, HintSource::GuardCF, 0, {});
        }
      }
    }
  }

  Image& img_;
  ByteReader r_;
  uint64_t base_ = 0;
  IMAGE_DATA_DIRECTORY dirs_[IMAGE_NUMBEROF_DIRECTORY_ENTRIES] = {};
  std::set<std::pair<uint64_t, int>> hint_seen_;
  uint64_t thunk_budget_ = 1u << 18;  // total import thunks across all descriptors
};

}  // namespace

Result<Image> parse_pe64(std::vector<uint8_t> bytes) {
  Image img;
  img.data = std::move(bytes);
  PeLoader loader(img);
  return loader.run();
}

}  // namespace vi::recomp
