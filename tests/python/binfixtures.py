"""Hand-built minimal ELF / PE images for parser tests (layouts per System V gABI and winnt.h)."""
from __future__ import annotations

import struct

ELF64_BASE = 0x400000
ELF64_ENTRY = 0x401000


def build_elf64_dyn() -> bytes:
    """Little-endian x86-64 ET_DYN: PT_LOAD + PT_DYNAMIC + PT_INTERP, no section headers, so DT_NEEDED
    must be resolved through DT_STRTAB (a virtual address) mapped by PT_LOAD."""
    interp_off, dynstr_off, dyn_off = 0x100, 0x140, 0x180
    interp = b"/lib64/ld-linux-x86-64.so.2\0"
    dynstr = b"\0libc.so.6\0libm.so.6\0libdemo.so.1\0"       # libc=1, libm=11, libdemo=21
    dyn = b"".join(struct.pack("<qQ", tag, val) for tag, val in [
        (1, 1), (1, 11),                                   # DT_NEEDED x2
        (14, 21),                                          # DT_SONAME
        (5, ELF64_BASE + dynstr_off),                      # DT_STRTAB (virtual address)
        (10, len(dynstr)),                                 # DT_STRSZ
        (0, 0)])                                           # DT_NULL
    total = dyn_off + len(dyn)
    ehdr = (b"\x7fELF" + bytes([2, 1, 1, 0]) + bytes(8)
            + struct.pack("<HHIQQQIHHHHHH", 3, 62, 1, ELF64_ENTRY, 0x40, 0, 0, 64, 56, 3, 64, 0, 0))
    phdrs = [
        struct.pack("<IIQQQQQQ", 1, 5, 0, ELF64_BASE, ELF64_BASE, total, total, 0x1000),             # LOAD R-X
        struct.pack("<IIQQQQQQ", 2, 6, dyn_off, ELF64_BASE + dyn_off, ELF64_BASE + dyn_off,
                    len(dyn), len(dyn), 8),                                                         # DYNAMIC RW-
        struct.pack("<IIQQQQQQ", 3, 4, interp_off, ELF64_BASE + interp_off, ELF64_BASE + interp_off,
                    len(interp), len(interp), 1),                                                   # INTERP R--
    ]
    img = bytearray(total)
    img[0:64] = ehdr
    ph = b"".join(phdrs)
    img[0x40:0x40 + len(ph)] = ph
    img[interp_off:interp_off + len(interp)] = interp
    img[dynstr_off:dynstr_off + len(dynstr)] = dynstr
    img[dyn_off:dyn_off + len(dyn)] = dyn
    return bytes(img)


def build_elf32_be_os_specific() -> bytes:
    """Big-endian ELF32 PowerPC with OS-specific e_type 0xFE10 and NO program headers: the dynamic
    section is only reachable via section headers (SHT_DYNAMIC, sh_link -> .dynstr)."""
    dynstr = b"\0libfoo.so.1\0"
    dyn = struct.pack(">iI", 1, 1) + struct.pack(">iI", 0, 0)
    shstr = b"\0.dynstr\0.dynamic\0.shstrtab\0"               # names at 1, 9, 18
    dynstr_off, dyn_off, shstr_off, shoff = 0x40, 0x60, 0x80, 0xC0
    sh = [bytes(40),
          struct.pack(">IIIIIIIIII", 1, 3, 0, 0, dynstr_off, len(dynstr), 0, 0, 1, 0),
          struct.pack(">IIIIIIIIII", 9, 6, 0, 0, dyn_off, len(dyn), 1, 0, 4, 8),
          struct.pack(">IIIIIIIIII", 18, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)]
    ehdr = (b"\x7fELF" + bytes([1, 2, 1, 0]) + bytes(8)
            + struct.pack(">HHIIIIIHHHHHH", 0xFE10, 20, 1, 0x10000, 0, shoff, 0, 52, 32, 0, 40, 4, 3))
    img = bytearray(shoff + 40 * len(sh))
    img[0:52] = ehdr
    img[dynstr_off:dynstr_off + len(dynstr)] = dynstr
    img[dyn_off:dyn_off + len(dyn)] = dyn
    img[shstr_off:shstr_off + len(shstr)] = shstr
    img[shoff:] = b"".join(sh)
    return bytes(img)


PE_IMAGE_BASE = 0x140000000


def build_pe64(dll: bool = False) -> bytes:
    """PE32+ AMD64 console image: .text + .rdata, import directory naming KERNEL32.dll and USER32.dll."""
    img = bytearray(0x600)
    img[0:2] = b"MZ"
    struct.pack_into("<I", img, 0x3C, 0x80)                                   # e_lfanew
    img[0x80:0x84] = b"PE\0\0"
    chars = 0x0022 | (0x2000 if dll else 0)                                   # EXECUTABLE_IMAGE|LARGE_ADDRESS_AWARE[|DLL]
    struct.pack_into("<HHIIIHH", img, 0x84, 0x8664, 2, 0x5F000000, 0, 0, 240, chars)
    opt = struct.pack("<HBBIIIIIQIIHHHHHHIIIIHHQQQQII",
                      0x20B, 14, 0, 0x200, 0x200, 0, 0x1000, 0x1000, PE_IMAGE_BASE, 0x1000, 0x200,
                      6, 0, 0, 0, 6, 0, 0, 0x3000, 0x200, 0, 3, 0x8160,
                      0x100000, 0x1000, 0x100000, 0x1000, 0, 16)
    dirs = [(0, 0)] * 16
    dirs[1] = (0x2000, 60)                                                    # IMAGE_DIRECTORY_ENTRY_IMPORT
    opt += b"".join(struct.pack("<II", va, sz) for va, sz in dirs)
    assert len(opt) == 240
    img[0x98:0x98 + 240] = opt
    secs = (struct.pack("<8sIIIIIIHHI", b".text", 0x100, 0x1000, 0x200, 0x200, 0, 0, 0, 0, 0x60000020)
            + struct.pack("<8sIIIIIIHHI", b".rdata", 0x200, 0x2000, 0x200, 0x400, 0, 0, 0, 0, 0x40000040))
    img[0x188:0x188 + len(secs)] = secs
    img[0x200] = 0xC3                                                         # ret

    def off(rva: int) -> int:
        return 0x400 + (rva - 0x2000)

    struct.pack_into("<IIIII", img, off(0x2000), 0x20C0, 0, 0, 0x2080, 0x20C0)   # KERNEL32.dll
    struct.pack_into("<IIIII", img, off(0x2014), 0x20D0, 0, 0, 0x2090, 0x20D0)   # USER32.dll
    # third descriptor (0x2028) stays all-zero: terminator
    img[off(0x2080):off(0x2080) + 13] = b"KERNEL32.dll\0"
    img[off(0x2090):off(0x2090) + 11] = b"USER32.dll\0"
    return bytes(img)
