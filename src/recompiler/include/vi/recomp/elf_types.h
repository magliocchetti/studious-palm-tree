#pragma once
// ELF64 on-disk structures and constants (System V gABI + x86-64 psABI). Plain trivially-copyable
// structs: the parser memcpy's them out of bounds-checked buffers; tests use them to build synthetic
// images. Natural alignment produces the exact on-disk layout (static_asserts below).
#include <cstdint>

namespace vi::recomp::elf {

struct Ehdr {
  uint8_t ident[16];
  uint16_t type;
  uint16_t machine;
  uint32_t version;
  uint64_t entry;
  uint64_t phoff;
  uint64_t shoff;
  uint32_t flags;
  uint16_t ehsize;
  uint16_t phentsize;
  uint16_t phnum;
  uint16_t shentsize;
  uint16_t shnum;
  uint16_t shstrndx;
};

struct Phdr {
  uint32_t type;
  uint32_t flags;
  uint64_t offset;
  uint64_t vaddr;
  uint64_t paddr;
  uint64_t filesz;
  uint64_t memsz;
  uint64_t align;
};

struct Shdr {
  uint32_t name;
  uint32_t type;
  uint64_t flags;
  uint64_t addr;
  uint64_t offset;
  uint64_t size;
  uint32_t link;
  uint32_t info;
  uint64_t addralign;
  uint64_t entsize;
};

struct Sym {
  uint32_t name;
  uint8_t info;
  uint8_t other;
  uint16_t shndx;
  uint64_t value;
  uint64_t size;
};

struct Rela {
  uint64_t offset;
  uint64_t info;
  int64_t addend;
};

struct Dyn {
  int64_t tag;
  uint64_t val;
};

static_assert(sizeof(Ehdr) == 64);
static_assert(sizeof(Phdr) == 56);
static_assert(sizeof(Shdr) == 64);
static_assert(sizeof(Sym) == 24);
static_assert(sizeof(Rela) == 24);
static_assert(sizeof(Dyn) == 16);

// e_ident
inline constexpr int EI_CLASS = 4, EI_DATA = 5, EI_VERSION = 6, EI_OSABI = 7;
inline constexpr uint8_t ELFCLASS64 = 2, ELFDATA2LSB = 1, EV_CURRENT = 1;
// e_type
inline constexpr uint16_t ET_NONE = 0, ET_REL = 1, ET_EXEC = 2, ET_DYN = 3, ET_CORE = 4;
inline constexpr uint16_t ET_LOOS = 0xFE00, ET_HIOS = 0xFEFF, ET_LOPROC = 0xFF00, ET_HIPROC = 0xFFFF;
// e_machine
inline constexpr uint16_t EM_X86_64 = 62;
// special section indices / counts
inline constexpr uint16_t SHN_UNDEF = 0, SHN_LORESERVE = 0xFF00, SHN_ABS = 0xFFF1, SHN_XINDEX = 0xFFFF;
inline constexpr uint16_t PN_XNUM = 0xFFFF;
// p_type
inline constexpr uint32_t PT_NULL = 0, PT_LOAD = 1, PT_DYNAMIC = 2, PT_INTERP = 3, PT_NOTE = 4, PT_PHDR = 6,
                          PT_TLS = 7, PT_GNU_EH_FRAME = 0x6474E550, PT_GNU_STACK = 0x6474E551,
                          PT_GNU_RELRO = 0x6474E552;
// p_flags
inline constexpr uint32_t PF_X = 1, PF_W = 2, PF_R = 4;
// sh_type
inline constexpr uint32_t SHT_NULL = 0, SHT_PROGBITS = 1, SHT_SYMTAB = 2, SHT_STRTAB = 3, SHT_RELA = 4,
                          SHT_HASH = 5, SHT_DYNAMIC = 6, SHT_NOTE = 7, SHT_NOBITS = 8, SHT_REL = 9,
                          SHT_DYNSYM = 11, SHT_INIT_ARRAY = 14, SHT_FINI_ARRAY = 15;
// sh_flags
inline constexpr uint64_t SHF_WRITE = 1, SHF_ALLOC = 2, SHF_EXECINSTR = 4;
// symbol binding / type
inline constexpr uint8_t STB_LOCAL = 0, STB_GLOBAL = 1, STB_WEAK = 2;
inline constexpr uint8_t STT_NOTYPE = 0, STT_OBJECT = 1, STT_FUNC = 2, STT_SECTION = 3, STT_FILE = 4,
                         STT_COMMON = 5, STT_TLS = 6, STT_GNU_IFUNC = 10;
inline constexpr uint8_t st_bind(uint8_t info) { return static_cast<uint8_t>(info >> 4); }
inline constexpr uint8_t st_type(uint8_t info) { return static_cast<uint8_t>(info & 0xF); }
inline constexpr uint8_t st_info(uint8_t bind, uint8_t type) { return static_cast<uint8_t>((bind << 4) | (type & 0xF)); }
// dynamic tags
inline constexpr int64_t DT_NULL = 0, DT_NEEDED = 1, DT_PLTRELSZ = 2, DT_PLTGOT = 3, DT_HASH = 4, DT_STRTAB = 5,
                         DT_SYMTAB = 6, DT_RELA = 7, DT_RELASZ = 8, DT_RELAENT = 9, DT_STRSZ = 10, DT_SYMENT = 11,
                         DT_INIT = 12, DT_FINI = 13, DT_SONAME = 14, DT_REL = 17, DT_PLTREL = 20, DT_JMPREL = 23,
                         DT_INIT_ARRAY = 25, DT_FINI_ARRAY = 26, DT_INIT_ARRAYSZ = 27, DT_FINI_ARRAYSZ = 28,
                         DT_PREINIT_ARRAY = 32, DT_PREINIT_ARRAYSZ = 33;
// x86-64 relocation types
inline constexpr uint32_t R_X86_64_NONE = 0, R_X86_64_64 = 1, R_X86_64_PC32 = 2, R_X86_64_COPY = 5,
                          R_X86_64_GLOB_DAT = 6, R_X86_64_JUMP_SLOT = 7, R_X86_64_RELATIVE = 8,
                          R_X86_64_DTPMOD64 = 16, R_X86_64_DTPOFF64 = 17, R_X86_64_TPOFF64 = 18,
                          R_X86_64_IRELATIVE = 37;
inline constexpr uint64_t r_info(uint32_t sym, uint32_t type) { return (static_cast<uint64_t>(sym) << 32) | type; }
inline constexpr uint32_t r_sym(uint64_t info) { return static_cast<uint32_t>(info >> 32); }
inline constexpr uint32_t r_type(uint64_t info) { return static_cast<uint32_t>(info & 0xFFFFFFFFu); }

}  // namespace vi::recomp::elf
