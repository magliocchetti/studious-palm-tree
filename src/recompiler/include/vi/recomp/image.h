#pragma once
// Format-neutral executable image model shared by the ELF64 and PE32+ loaders, the CFG recovery,
// the compatibility scanner and the lifter.
//
// Addresses are guest virtual addresses at the image's *preferred* base (PE ImageBase / ELF p_vaddr).
// The address space is described by `segments` (ELF PT_LOAD, or one synthesized segment per PE section
// plus the PE header); `sections` carry names/permissions for reporting. All reads through Image are
// bounds-checked against both the segment and the underlying file bytes.
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"
#include "vi/recomp/result.h"

namespace vi::recomp {

enum class ImageFormat : uint8_t { Unknown, Elf64, Pe64 };

enum Perm : uint32_t { kPermNone = 0, kPermR = 1, kPermW = 2, kPermX = 4 };

struct Section {
  std::string name;
  uint64_t vaddr = 0;  // 0 for non-allocated ELF sections
  uint64_t vsize = 0;
  uint64_t file_offset = 0;
  uint64_t file_size = 0;  // bytes actually backed by the file (0 for .bss / NOBITS)
  uint32_t perms = kPermNone;
  uint32_t raw_type = 0;   // ELF sh_type (0 for PE)
  uint64_t raw_flags = 0;  // ELF sh_flags / PE Characteristics
  bool mapped = false;     // occupies guest address space at run time (SHF_ALLOC / every PE section)
};

// Loadable region. Only segments with `loadable == true` participate in address translation.
struct Segment {
  uint32_t type = 0;  // ELF p_type; PE: 1 for sections, 0x50450000 ('PE') for the header pseudo-segment
  uint64_t vaddr = 0;
  uint64_t vsize = 0;
  uint64_t file_offset = 0;
  uint64_t file_size = 0;  // clamped to what the file really contains
  uint32_t perms = kPermNone;
  uint64_t align = 0;
  bool loadable = false;
  std::string name;  // PE section name / ELF type name
};

enum class SymbolKind : uint8_t { Unknown, Function, Object, Tls, Other };

struct Symbol {
  std::string name;
  uint64_t addr = 0;
  uint64_t size = 0;
  SymbolKind kind = SymbolKind::Unknown;
  bool global = false;
  bool defined = false;
  bool dynamic = false;  // from .dynsym / PT_DYNAMIC
};

struct Import {
  std::string library;  // PE: DLL name. ELF: empty (symbol binding is decided by the dynamic linker)
  std::string name;     // empty when imported by ordinal
  uint16_t ordinal = 0;
  uint16_t hint = 0;
  bool by_ordinal = false;
  bool delay_load = false;
  uint64_t slot = 0;  // address of the IAT / GOT slot the loader patches
};

struct Export {
  std::string name;  // empty for ordinal-only exports
  uint32_t ordinal = 0;
  uint64_t addr = 0;      // 0 for forwarders
  std::string forwarder;  // PE "DLL.Func" forwarder string
};

struct Relocation {
  uint64_t addr = 0;
  uint32_t type = 0;   // ELF R_X86_64_* or PE IMAGE_REL_BASED_*
  int64_t addend = 0;  // ELF RELA addend (0 for PE)
  std::string symbol;  // ELF symbol name (may be empty)
};

enum class HintSource : uint8_t {
  Entry,
  Export,
  Symbol,
  Pdata,
  InitArray,
  FiniArray,
  PreinitArray,
  Init,
  Fini,
  TlsCallback,
  GuardCF,
  CallTarget,
  User,
};

struct FunctionHint {
  uint64_t addr = 0;
  uint64_t size = 0;  // 0 if unknown (pdata / ELF st_size give real sizes)
  HintSource source = HintSource::User;
  std::string name;
};

struct PeInfo {
  uint32_t timestamp = 0;
  uint16_t characteristics = 0;
  uint16_t subsystem = 0;
  uint16_t dll_characteristics = 0;
  uint32_t size_of_image = 0;
  uint32_t size_of_headers = 0;
  uint32_t section_alignment = 0;
  uint32_t file_alignment = 0;
  uint32_t pdata_entries = 0;         // RUNTIME_FUNCTION records
  uint32_t pdata_chained = 0;         // UNW_FLAG_CHAININFO / indirect records (function fragments)
  uint32_t base_reloc_blocks = 0;
  bool has_load_config = false;
  uint32_t load_config_size = 0;
  uint64_t security_cookie = 0;       // VA (0 if absent)
  uint64_t guard_cf_function_count = 0;
  uint32_t guard_flags = 0;
  uint32_t delay_import_descriptors = 0;
};

struct ElfInfo {
  uint8_t os_abi = 0;
  uint16_t e_type = 0;
  std::string interp;
  std::string soname;
  uint64_t init = 0;
  uint64_t fini = 0;
  std::vector<uint64_t> init_array;
  std::vector<uint64_t> fini_array;
  std::vector<uint64_t> preinit_array;
  bool has_dynamic = false;
};

struct Image {
  ImageFormat format = ImageFormat::Unknown;
  std::string machine;  // "x86-64"
  std::string type;     // ELF: "exec"/"dyn"/"os-specific(0xfe10)"...; PE: "dll"/"exe"
  uint64_t image_base = 0;
  uint64_t entry = 0;
  bool has_entry = false;

  std::vector<Section> sections;
  std::vector<Segment> segments;
  std::vector<Symbol> symbols;
  std::vector<std::string> needed;  // ELF DT_NEEDED / PE import DLL names (incl. delay-load)
  std::vector<Import> imports;
  std::vector<Export> exports;
  std::vector<Relocation> relocations;
  std::vector<FunctionHint> function_hints;
  std::vector<uint64_t> tls_callbacks;
  std::vector<std::string> warnings;  // non-fatal irregularities found while parsing
  PeInfo pe;
  ElfInfo elf;

  std::vector<uint8_t> data;  // raw file contents (owned)

  // ---- address-space queries (bounds-checked) ----
  const Segment* segment_for(uint64_t va) const;  // loadable segment containing va
  const Section* section_for(uint64_t va) const;  // mapped section containing va
  bool is_mapped(uint64_t va) const { return segment_for(va) != nullptr; }
  bool is_executable(uint64_t va) const;
  std::optional<uint64_t> va_to_offset(uint64_t va) const;  // only for file-backed bytes
  // Bytes from va to the end of its loadable segment (incl. zero-filled tail); 0 if unmapped.
  uint64_t mapped_extent(uint64_t va) const;
  // Contiguous file-backed bytes from va to the end of the containing segment's file part.
  std::span<const uint8_t> file_bytes_at(uint64_t va) const;
  // Loader view: bytes past the file-backed part of a segment read as zero. False if any byte unmapped.
  bool read(uint64_t va, void* dst, size_t n) const;
  template <class T>
  std::optional<T> read_value(uint64_t va) const {
    T v{};
    if (!read(va, &v, sizeof v)) return std::nullopt;
    return v;
  }
  std::optional<std::string> read_cstr(uint64_t va, size_t max_len = 4096) const;

  // Best name for an address (export, then symbol); empty if none.
  std::string name_at(uint64_t va) const;
  // Import whose slot (IAT/GOT entry) is at va, if any.
  const Import* import_for_slot(uint64_t va) const;
  // Address of an export / defined symbol by name.
  std::optional<uint64_t> address_of(std::string_view name) const;
};

std::string_view to_string(ImageFormat f);
std::string_view to_string(HintSource s);
std::string_view to_string(SymbolKind k);
std::string perms_string(uint32_t perms);  // "r-x"
std::string hex_addr(uint64_t v);           // "0x180001000"
std::optional<uint64_t> parse_u64(std::string_view s);  // decimal or 0x-hex

// Parse any supported format (auto-detected from the magic bytes).
Result<Image> parse_image(std::vector<uint8_t> bytes);
Result<Image> load_image_file(const std::string& path);
Result<std::vector<uint8_t>> read_file_bytes(const std::string& path, uint64_t max_size = 1ull << 31);

// Format-specific entry points.
Result<Image> parse_elf64(std::vector<uint8_t> bytes);
Result<Image> parse_pe64(std::vector<uint8_t> bytes);

// Machine-readable summary (the `vi_recomp info` output). `max_list` bounds long lists (0 = unbounded).
json::Value image_to_json(const Image& img, size_t max_list = 0);

}  // namespace vi::recomp
