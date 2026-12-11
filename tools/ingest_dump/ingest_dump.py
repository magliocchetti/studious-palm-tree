#!/usr/bin/env python3
"""ingest_dump -- title-agnostic, strictly read-only inventory of a raw dump tree.

Pipeline (never executes, decrypts or modifies anything under the input root):
  a. optional Windows Defender custom scan of the input root
     (MpCmdRun -Scan -ScanType 3 -File <root> -DisableRemediation; exit code 2 = threat or scan error => abort)
  b. deterministic (sorted) walk; streaming SHA-256 in 8 MiB chunks; resumable cache keyed by
     (relpath, size, mtime_ns); parallel workers via ProcessPoolExecutor (default min(4, cpu))
  c. optional --verify against a sha256sum-style file ('<hex>  <relpath>') -> OK / MISMATCH / MISSING
  d. format identification by magic bytes (table below; every entry cites its public source)
  e. Shannon entropy of the first 1 MiB (+ a 1 MiB middle sample for files larger than 2 MiB)
  f. bounds-checked ELF / PE header parsing (program headers, DT_NEEDED, sections, imports)
  g. outputs in --out (default dumps/analysis): manifest.json, modules.json, SUMMARY.md, hashcache.json

Usage:
  .venv/Scripts/python.exe -I tools/ingest_dump/ingest_dump.py [--root dumps/raw] [--out dumps/analysis]
      [--no-defender] [--verify SHA256SUMS] [--workers N] [--progress-every N]

Exit codes: 0 ok; 1 verification failed (MISMATCH/MISSING/malformed lines);
            2 usage error, or aborted because Defender reported a threat or a scan error.
"""
from __future__ import annotations

import argparse
import concurrent.futures as cf
import datetime as _dt
import hashlib
import json
import math
import os
import re
import struct
import subprocess
import sys
import time
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path
from typing import Any, BinaryIO

TOOL_VERSION = "1.0.0"
# Bump whenever identify()/parsers change: cached analyses are then recomputed (cached hashes reused).
ANALYSIS_VERSION = 2
CACHE_SCHEMA = "vi.ingest_dump.hashcache/1"
MANIFEST_SCHEMA = "vi.ingest_dump.manifest/1"
MODULES_SCHEMA = "vi.ingest_dump.modules/1"

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_INPUT = ROOT / "dumps" / "raw"
DEFAULT_OUTPUT = ROOT / "dumps" / "analysis"
DEFAULT_DEFENDER = Path(r"C:\Program Files\Windows Defender\MpCmdRun.exe")

HASH_CHUNK = 8 * 1024 * 1024        # streaming read size for SHA-256
ENTROPY_SAMPLE = 1024 * 1024        # head sample (and middle sample) size
HIGH_ENTROPY_BITS = 7.5             # >= this (bits/byte) in any sample => compressed-or-encrypted
TEXT_PROBE = 64 * 1024              # bytes inspected by the text/JSON/XML heuristics
JSON_FULL_PARSE_LIMIT = 16 * 1024 * 1024
CACHE_SAVE_INTERVAL_S = 30.0        # periodic cache flush so an interrupted run resumes

SELF_NOTE = ("signed/encrypted SELF container - this toolkit does not decrypt; "
             "supply decrypted executables you are legally entitled to")
CONTAINER_NOTES = {
    "self": SELF_NOTE,
    "pkg": "package container (entries are normally encrypted) - this toolkit does not decrypt or unpack it",
    "xvd": "virtual-disk container (normally signed/encrypted) - this toolkit does not decrypt or unpack it",
}


# =============================================================================================
# Small helpers
# =============================================================================================
def human_size(n: float) -> str:
    for unit in ("B", "KiB", "MiB", "GiB"):
        if abs(n) < 1024:
            return f"{n:.0f} {unit}" if unit == "B" else f"{n:.2f} {unit}"
        n /= 1024
    return f"{n:.2f} TiB"


def utc_now() -> str:
    return _dt.datetime.now(_dt.timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


def shannon_entropy(data: bytes) -> float:
    """Shannon entropy in bits/byte (0..8). Counter runs the per-byte loop in C (~60 ms/MiB)."""
    n = len(data)
    if n == 0:
        return 0.0
    ent = 0.0
    for c in Counter(data).values():
        p = c / n
        ent -= p * math.log2(p)
    return ent


def atomic_write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + f".tmp{os.getpid()}")
    with open(tmp, "w", encoding="utf-8", errors="backslashreplace", newline="\n") as f:
        f.write(text)
    os.replace(tmp, path)


def _configure_stdio() -> None:
    # Under `python -I` PYTHONUTF8/PYTHONIOENCODING are ignored and redirected stdio may be cp1252;
    # never crash on an unencodable path name.
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(errors="backslashreplace")  # type: ignore[union-attr]
        except (AttributeError, ValueError):
            pass


def run_defender(exe: Path, target: Path, timeout: int) -> dict[str, Any]:
    """Custom Defender scan of `target`. Exit code 0 = no malware found; 2 = malware found or scan
    errors; the exit code does not tell the two apart, so both are recorded under the status "threat"
    (fails closed). With -DisableRemediation no action is applied after a detection, so the input tree
    is not modified. Source: Microsoft Learn, "Configure and manage Microsoft Defender Antivirus with
    the MpCmdRun command-line tool".
    A `.py` exe path is a test stand-in and is run with the current interpreter."""
    result: dict[str, Any] = {"exe": str(exe), "target": str(target), "exit_code": None}
    if not exe.exists():
        result["status"] = "unavailable"
        return result
    cmd = [str(exe), "-Scan", "-ScanType", "3", "-File", str(target), "-DisableRemediation"]
    if exe.suffix.lower() == ".py":
        cmd = [sys.executable, "-I", *cmd]
    try:
        p = subprocess.run(cmd, capture_output=True, timeout=timeout, check=False)
    except subprocess.TimeoutExpired:
        result["status"] = "timeout"
        return result
    except OSError as ex:
        result["status"] = "error"
        result["error"] = str(ex)
        return result
    out = (p.stdout + p.stderr).replace(b"\x00", b"").decode("utf-8", errors="replace")
    result["exit_code"] = p.returncode
    result["status"] = {0: "clean", 2: "threat"}.get(p.returncode, "error")
    result["output_tail"] = out.strip().splitlines()[-10:]
    return result


# =============================================================================================
# Bounds-checked binary access
# =============================================================================================
class ParseError(Exception):
    """Raised when a structure would be read outside the file or is malformed."""


class Blob:
    """Random-access reader over an open binary file; every read is bounds-checked."""

    def __init__(self, f: BinaryIO, size: int) -> None:
        self._f = f
        self.size = size

    def read(self, off: int, n: int) -> bytes:
        if off < 0 or n < 0 or off > self.size or n > self.size - off:
            raise ParseError(f"read of {n} bytes at {off:#x} is outside the file ({self.size} bytes)")
        self._f.seek(off)
        data = self._f.read(n)
        if len(data) != n:
            raise ParseError(f"short read at {off:#x}")
        return data

    def unpack(self, fmt: str, off: int) -> tuple[Any, ...]:
        return struct.unpack(fmt, self.read(off, struct.calcsize(fmt)))

    def cstr(self, off: int, limit: int = 1024, end: int | None = None) -> str:
        """NUL-terminated string at `off`; never reads past `end` (exclusive) or `limit` bytes."""
        hard_end = self.size if end is None else min(end, self.size)
        if off < 0 or off >= hard_end:
            raise ParseError(f"string offset {off:#x} outside bounds")
        raw = self.read(off, min(limit, hard_end - off))
        nul = raw.find(b"\0")
        if nul < 0:
            raise ParseError(f"unterminated string at {off:#x}")
        return raw[:nul].decode("utf-8", errors="backslashreplace")


def _flags(value: int, table: list[tuple[int, str]]) -> list[str]:
    return [name for bit, name in table if value & bit]


# =============================================================================================
# ELF (System V gABI; struct layouts cross-checked against Go's debug/elf Header32/64, Prog32/64,
# Section32/64, Dyn32/64). Never executes or relocates anything: pure header reads.
# =============================================================================================
ELF_TYPES = {0: "NONE", 1: "REL", 2: "EXEC", 3: "DYN", 4: "CORE"}
ELF_MACHINES = {2: "SPARC", 3: "x86", 8: "MIPS", 20: "PowerPC", 21: "PowerPC64", 22: "S390",
                40: "ARM", 62: "x86-64", 183: "AArch64", 243: "RISC-V", 258: "LoongArch"}
PT_NAMES = {0: "NULL", 1: "LOAD", 2: "DYNAMIC", 3: "INTERP", 4: "NOTE", 5: "SHLIB", 6: "PHDR",
            7: "TLS", 0x6474E550: "GNU_EH_FRAME", 0x6474E551: "GNU_STACK",
            0x6474E552: "GNU_RELRO", 0x6474E553: "GNU_PROPERTY"}
PT_LOAD, PT_DYNAMIC, PT_INTERP = 1, 2, 3
DT_NULL, DT_NEEDED, DT_STRTAB, DT_STRSZ, DT_SONAME, DT_RPATH, DT_RUNPATH = 0, 1, 5, 10, 14, 15, 29
SHT_DYNAMIC, SHT_NOBITS = 6, 8
MAX_PHDRS = 4096
MAX_SHDRS = 65535
MAX_LISTED_SECTIONS = 512
MAX_DYN_ENTRIES = 1 << 16


def _elf_type_name(t: int) -> str:
    if t in ELF_TYPES:
        return ELF_TYPES[t]
    if 0xFE00 <= t <= 0xFEFF:          # ET_LOOS..ET_HIOS: OS-specific, reported numerically only
        return f"OS-specific({t:#06x})"
    if 0xFF00 <= t <= 0xFFFF:          # ET_LOPROC..ET_HIPROC
        return f"processor-specific({t:#06x})"
    return f"unknown({t:#06x})"


def _pt_name(t: int) -> str:
    if t in PT_NAMES:
        return PT_NAMES[t]
    if 0x60000000 <= t <= 0x6FFFFFFF:  # PT_LOOS..PT_HIOS
        return f"OS-specific({t:#x})"
    if 0x70000000 <= t <= 0x7FFFFFFF:  # PT_LOPROC..PT_HIPROC
        return f"processor-specific({t:#x})"
    return f"unknown({t:#x})"


def _rwx(flags: int) -> str:
    return ("R" if flags & 4 else "-") + ("W" if flags & 2 else "-") + ("X" if flags & 1 else "-")


def parse_elf(blob: Blob) -> dict[str, Any]:
    ident = blob.read(0, 16)
    ei_class, ei_data = ident[4], ident[5]
    if ei_class not in (1, 2):
        raise ParseError(f"invalid EI_CLASS {ei_class}")
    if ei_data not in (1, 2):
        raise ParseError(f"invalid EI_DATA {ei_data}")
    is64 = ei_class == 2
    e = "<" if ei_data == 1 else ">"
    if is64:
        hdr = blob.unpack(e + "HHIQQQIHHHHHH", 16)
        ph_fmt, ph_size, sh_fmt, sh_size, dyn_fmt = e + "IIQQQQQQ", 56, e + "IIQQQQIIQQ", 64, e + "qQ"
    else:
        hdr = blob.unpack(e + "HHIIIIIHHHHHH", 16)
        ph_fmt, ph_size, sh_fmt, sh_size, dyn_fmt = e + "IIIIIIII", 32, e + "IIIIIIIIII", 40, e + "iI"
    (e_type, e_machine, e_version, e_entry, e_phoff, e_shoff, e_flags, _e_ehsize,
     e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx) = hdr
    errors: list[str] = []
    info: dict[str, Any] = {
        "class": "ELF64" if is64 else "ELF32",
        "endianness": "little" if ei_data == 1 else "big",
        "osabi": ident[7],
        "abiversion": ident[8],
        "type": _elf_type_name(e_type),
        "type_value": e_type,
        "machine": ELF_MACHINES.get(e_machine, f"unknown({e_machine})"),
        "machine_value": e_machine,
        "version": e_version,
        "entry": e_entry,
        "flags": e_flags,
        "phnum": e_phnum,
        "shnum": e_shnum,
    }

    # ---- program headers (loader view) ----
    phdrs: list[dict[str, Any]] = []
    if e_phnum and e_phoff:
        if e_phentsize < ph_size:
            errors.append(f"e_phentsize {e_phentsize} smaller than {ph_size}")
        else:
            for i in range(min(e_phnum, MAX_PHDRS)):
                try:
                    raw = blob.unpack(ph_fmt, e_phoff + i * e_phentsize)
                except ParseError as ex:
                    errors.append(f"program header {i}: {ex}")
                    break
                if is64:
                    p_type, p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, p_memsz, p_align = raw
                else:
                    p_type, p_offset, p_vaddr, _p_paddr, p_filesz, p_memsz, p_flags, p_align = raw
                phdrs.append({"type": _pt_name(p_type), "type_value": p_type, "offset": p_offset,
                              "vaddr": p_vaddr, "filesz": p_filesz, "memsz": p_memsz,
                              "flags": _rwx(p_flags), "align": p_align})
    info["program_headers"] = phdrs

    # ---- section headers (optional; linker view) ----
    sections: list[dict[str, Any]] = []
    if e_shnum and e_shoff:
        if e_shentsize < sh_size:
            errors.append(f"e_shentsize {e_shentsize} smaller than {sh_size}")
        else:
            for i in range(min(e_shnum, MAX_SHDRS)):
                try:
                    (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_sz, sh_link, _sh_info,
                     _sh_align, _sh_entsize) = blob.unpack(sh_fmt, e_shoff + i * e_shentsize)
                except ParseError as ex:
                    errors.append(f"section header {i}: {ex}")
                    break
                sections.append({"name_off": sh_name, "type": sh_type, "flags": sh_flags,
                                 "addr": sh_addr, "offset": sh_offset, "size": sh_sz, "link": sh_link})
            if 0 < e_shstrndx < len(sections) and sections[e_shstrndx]["type"] != SHT_NOBITS:
                st = sections[e_shstrndx]
                for s in sections:
                    try:
                        s["name"] = blob.cstr(st["offset"] + s["name_off"], 256, st["offset"] + st["size"])
                    except ParseError:
                        s["name"] = None
    info["sections"] = [{"name": s.get("name"), "type": s["type"], "addr": s["addr"],
                         "offset": s["offset"], "size": s["size"]} for s in sections[:MAX_LISTED_SECTIONS]]

    # ---- PT_INTERP ----
    for ph in phdrs:
        if ph["type_value"] == PT_INTERP:
            try:
                info["interp"] = blob.cstr(ph["offset"], 4096, ph["offset"] + ph["filesz"])
            except ParseError as ex:
                errors.append(f"PT_INTERP: {ex}")
            break

    # ---- dynamic section: DT_NEEDED / DT_SONAME / DT_RPATH / DT_RUNPATH ----
    try:
        info.update(_elf_dynamic(blob, phdrs, sections, dyn_fmt, struct.calcsize(dyn_fmt)))
        if (info.get("dynamic") or {}).get("truncated"):
            errors.append(f"dynamic: {info['dynamic']['truncated']}")
    except ParseError as ex:
        errors.append(f"dynamic: {ex}")
    info.setdefault("needed", [])
    info["errors"] = errors
    return info


def _elf_vaddr_to_offset(phdrs: list[dict[str, Any]], addr: int) -> int | None:
    for ph in phdrs:
        if ph["type_value"] == PT_LOAD and ph["vaddr"] <= addr < ph["vaddr"] + ph["filesz"]:
            return ph["offset"] + (addr - ph["vaddr"])
    return None


def _elf_dynamic(blob: Blob, phdrs: list[dict[str, Any]], sections: list[dict[str, Any]],
                 dyn_fmt: str, dyn_size: int) -> dict[str, Any]:
    dyn_off = dyn_len = None
    strtab_from_link: tuple[int, int] | None = None
    origin = None
    for ph in phdrs:
        if ph["type_value"] == PT_DYNAMIC:
            dyn_off, dyn_len, origin = ph["offset"], ph["filesz"], "PT_DYNAMIC"
            break
    if dyn_off is None:  # no program headers (e.g. relocatable object): fall back to SHT_DYNAMIC
        for s in sections:
            if s["type"] == SHT_DYNAMIC:
                dyn_off, dyn_len, origin = s["offset"], s["size"], "SHT_DYNAMIC"
                if 0 <= s["link"] < len(sections):
                    ln = sections[s["link"]]
                    strtab_from_link = (ln["offset"], ln["offset"] + ln["size"])
                break
    if dyn_off is None:
        return {"dynamic": None}

    entries: list[tuple[int, int]] = []
    truncated: str | None = None
    for i in range(min(dyn_len // dyn_size, MAX_DYN_ENTRIES)):
        try:
            tag, val = blob.unpack(dyn_fmt, dyn_off + i * dyn_size)
        except ParseError as ex:
            # Truncated file / oversized p_filesz: keep the entries that were readable.
            truncated = f"dynamic table truncated at entry {i}: {ex}"
            break
        if tag == DT_NULL:
            break
        entries.append((tag, val))
    tags = {t: v for t, v in reversed(entries)}  # first occurrence wins
    out: dict[str, Any] = {"dynamic": {"origin": origin, "entries": len(entries)}}
    if truncated:
        out["dynamic"]["truncated"] = truncated

    # DT_STRTAB is a virtual address: map it through PT_LOAD, else through a section with that address.
    str_range: tuple[int, int] | None = None
    if DT_STRTAB in tags:
        addr = tags[DT_STRTAB]
        off = _elf_vaddr_to_offset(phdrs, addr)
        if off is None:
            for s in sections:
                if s["addr"] == addr and s["type"] != SHT_NOBITS:
                    off = s["offset"]
                    break
        if off is not None:
            strsz = tags.get(DT_STRSZ, 0)
            str_range = (off, off + strsz if strsz else blob.size)
    if str_range is None:
        str_range = strtab_from_link
    if str_range is None:
        out["dynamic"]["error"] = "DT_STRTAB could not be mapped to a file offset"
        return out

    def s(v: int) -> str | None:
        try:
            return blob.cstr(str_range[0] + v, 4096, str_range[1])
        except ParseError:
            return None

    out["needed"] = [n for n in (s(v) for t, v in entries if t == DT_NEEDED) if n is not None]
    for key, tag in (("soname", DT_SONAME), ("rpath", DT_RPATH), ("runpath", DT_RUNPATH)):
        if tag in tags:
            out[key] = s(tags[tag])
    return out


# =============================================================================================
# PE/COFF (Microsoft PE/COFF specification; layouts verified against winnt.h in Windows SDK
# 10.0.28000: IMAGE_DOS_HEADER.e_lfanew @0x3C, IMAGE_FILE_HEADER (20 bytes),
# IMAGE_OPTIONAL_HEADER32/64, IMAGE_SECTION_HEADER (40), IMAGE_IMPORT_DESCRIPTOR (20),
# IMAGE_DELAYLOAD_DESCRIPTOR (32)).
# =============================================================================================
PE_MACHINES = {0x014C: "I386", 0x0162: "R3000", 0x0166: "R4000", 0x0168: "R10000",
               0x0169: "WCEMIPSV2", 0x0184: "ALPHA", 0x01A2: "SH3", 0x01A3: "SH3DSP", 0x01A4: "SH3E",
               0x01A6: "SH4", 0x01A8: "SH5", 0x01C0: "ARM", 0x01C2: "THUMB", 0x01C4: "ARMNT",
               0x01D3: "AM33", 0x01F0: "POWERPC", 0x01F1: "POWERPCFP", 0x0200: "IA64",
               0x0266: "MIPS16", 0x0284: "ALPHA64", 0x0366: "MIPSFPU", 0x0466: "MIPSFPU16",
               0x0520: "TRICORE", 0x0CEF: "CEF", 0x0EBC: "EBC", 0x8664: "AMD64", 0x9041: "M32R",
               0xAA64: "ARM64", 0xC0EE: "CEE"}
PE_FILE_CHARACTERISTICS = [
    (0x0001, "RELOCS_STRIPPED"), (0x0002, "EXECUTABLE_IMAGE"), (0x0004, "LINE_NUMS_STRIPPED"),
    (0x0008, "LOCAL_SYMS_STRIPPED"), (0x0010, "AGGRESIVE_WS_TRIM"), (0x0020, "LARGE_ADDRESS_AWARE"),
    (0x0080, "BYTES_REVERSED_LO"), (0x0100, "32BIT_MACHINE"), (0x0200, "DEBUG_STRIPPED"),
    (0x0400, "REMOVABLE_RUN_FROM_SWAP"), (0x0800, "NET_RUN_FROM_SWAP"), (0x1000, "SYSTEM"),
    (0x2000, "DLL"), (0x4000, "UP_SYSTEM_ONLY"), (0x8000, "BYTES_REVERSED_HI")]
PE_SUBSYSTEMS = {0: "UNKNOWN", 1: "NATIVE", 2: "WINDOWS_GUI", 3: "WINDOWS_CUI", 5: "OS2_CUI",
                 7: "POSIX_CUI", 8: "NATIVE_WINDOWS", 9: "WINDOWS_CE_GUI", 10: "EFI_APPLICATION",
                 11: "EFI_BOOT_SERVICE_DRIVER", 12: "EFI_RUNTIME_DRIVER", 13: "EFI_ROM", 14: "XBOX",
                 16: "WINDOWS_BOOT_APPLICATION", 17: "XBOX_CODE_CATALOG"}
PE_DLL_CHARACTERISTICS = [
    (0x0020, "HIGH_ENTROPY_VA"), (0x0040, "DYNAMIC_BASE"), (0x0080, "FORCE_INTEGRITY"),
    (0x0100, "NX_COMPAT"), (0x0200, "NO_ISOLATION"), (0x0400, "NO_SEH"), (0x0800, "NO_BIND"),
    (0x1000, "APPCONTAINER"), (0x2000, "WDM_DRIVER"), (0x4000, "GUARD_CF"),
    (0x8000, "TERMINAL_SERVER_AWARE")]
IMAGE_FILE_DLL = 0x2000
OPT_MAGIC_PE32, OPT_MAGIC_PE32PLUS, OPT_MAGIC_ROM = 0x10B, 0x20B, 0x107
DIR_IMPORT, DIR_DELAY_IMPORT, DIR_CLR = 1, 13, 14
IMAGE_NUMBEROF_DIRECTORY_ENTRIES = 16
# (descriptor size, offset of the DLL-name RVA field), per winnt.h:
IMPORT_DESCRIPTOR = (20, 12)         # IMAGE_IMPORT_DESCRIPTOR, .Name
DELAYLOAD_DESCRIPTOR = (32, 4)       # IMAGE_DELAYLOAD_DESCRIPTOR, .DllNameRVA
MAX_PE_SECTIONS = 4096
MAX_IMPORT_DESCRIPTORS = 4096


def _pe_rva_to_offset(rva: int, sections: list[dict[str, Any]], size_of_headers: int,
                      file_size: int) -> int | None:
    for s in sections:
        span = max(s["virtual_size"], s["raw_size"])
        if s["virtual_address"] <= rva < s["virtual_address"] + span:
            delta = rva - s["virtual_address"]
            if delta >= s["raw_size"]:
                return None  # inside the zero-filled tail of the section: not backed by file data
            off = s["raw_offset"] + delta
            return off if off < file_size else None
    if rva < size_of_headers and rva < file_size:
        return rva
    return None


def _pe_dll_names(blob: Blob, dir_rva: int, sections: list[dict[str, Any]], soh: int,
                  desc_size: int, name_field: int, image_base: int, delay: bool,
                  errors: list[str]) -> list[str]:
    names: list[str] = []
    off = _pe_rva_to_offset(dir_rva, sections, soh, blob.size)
    if off is None:
        errors.append(f"{'delay-' if delay else ''}import directory RVA {dir_rva:#x} not file-backed")
        return names
    for i in range(MAX_IMPORT_DESCRIPTORS):
        try:
            raw = blob.read(off + i * desc_size, desc_size)
        except ParseError as ex:
            errors.append(f"import descriptor {i}: {ex}")
            break
        if raw == bytes(desc_size):
            break  # terminating all-zero descriptor
        name_ref = struct.unpack_from("<I", raw, name_field)[0]
        if name_ref == 0:
            # A NULL Name field is not a name: RVA 0 would map to the DOS header and yield a bogus
            # "MZ..." DLL name. Record it instead of reporting a fabricated import.
            errors.append(f"{'delay-' if delay else ''}import descriptor {i}: NULL name RVA")
            continue
        if delay and not (struct.unpack_from("<I", raw, 0)[0] & 1):
            # Delay-load version 1 (Attributes.RvaBased == 0) stores VAs instead of RVAs.
            name_ref = name_ref - image_base if name_ref >= image_base else name_ref
        name_off = _pe_rva_to_offset(name_ref, sections, soh, blob.size)
        if name_off is None:
            errors.append(f"import descriptor {i}: name RVA {name_ref:#x} not file-backed")
            continue
        try:
            names.append(blob.cstr(name_off, 512))
        except ParseError as ex:
            errors.append(f"import descriptor {i}: {ex}")
    return names


def parse_pe(blob: Blob) -> tuple[str, dict[str, Any]]:
    """Returns ("pe", info) for PE images or ("mz", info) for DOS MZ executables without PE header."""
    e_lfanew = blob.unpack("<I", 0x3C)[0]
    try:
        sig = blob.read(e_lfanew, 4)
    except ParseError:
        return "mz", {"e_lfanew": e_lfanew, "note": "e_lfanew points outside the file (DOS executable or truncated)"}
    if sig != b"PE\0\0":
        new_sig = sig[:2].decode("latin-1") if sig[:2] in (b"NE", b"LE", b"LX") else None
        return "mz", {"e_lfanew": e_lfanew, "new_header_signature": new_sig}

    errors: list[str] = []
    info: dict[str, Any] = {"kind": "unknown", "machine": "unknown", "is_dll": False, "sections": [],
                            "imports": [], "delay_imports": [], "clr": False, "errors": errors}
    try:
        _parse_pe_body(blob, e_lfanew, info, errors)
    except ParseError as ex:  # truncated/corrupt headers: keep what was parsed, record why it stopped
        errors.append(str(ex))
    return "pe", info


def _parse_pe_body(blob: Blob, e_lfanew: int, info: dict[str, Any], errors: list[str]) -> None:
    machine, nsec, timestamp, _symptr, _nsym, opt_size, chars = blob.unpack("<HHIIIHH", e_lfanew + 4)
    opt_off = e_lfanew + 24
    info.update({
        "machine": PE_MACHINES.get(machine, f"unknown({machine:#06x})"),
        "machine_value": machine,
        "characteristics": chars,
        "characteristics_flags": _flags(chars, PE_FILE_CHARACTERISTICS),
        "is_dll": bool(chars & IMAGE_FILE_DLL),
        "timestamp": timestamp,
        "number_of_sections": nsec,
    })
    magic = blob.unpack("<H", opt_off)[0] if opt_size >= 2 else None
    kind = {OPT_MAGIC_PE32: "PE32", OPT_MAGIC_PE32PLUS: "PE32+", OPT_MAGIC_ROM: "ROM"}.get(
        magic if magic is not None else -1, f"unknown-optional-header({magic})")
    info["kind"] = kind

    image_base = size_of_headers = 0
    dirs: list[tuple[int, int]] = []
    if kind in ("PE32", "PE32+"):
        pe64 = kind == "PE32+"
        dd_off = 112 if pe64 else 96          # offset of DataDirectory[] inside the optional header
        if opt_size < dd_off:
            errors.append(f"SizeOfOptionalHeader {opt_size} too small for {kind}")
        else:
            info["entry_rva"] = blob.unpack("<I", opt_off + 16)[0]
            image_base = blob.unpack("<Q", opt_off + 24)[0] if pe64 else blob.unpack("<I", opt_off + 28)[0]
            info["image_base"] = image_base
            info["size_of_image"] = blob.unpack("<I", opt_off + 56)[0]
            size_of_headers = blob.unpack("<I", opt_off + 60)[0]
            info["size_of_headers"] = size_of_headers
            subsystem, dll_chars = blob.unpack("<HH", opt_off + 68)
            info["subsystem"] = PE_SUBSYSTEMS.get(subsystem, f"unknown({subsystem})")
            info["subsystem_value"] = subsystem
            info["dll_characteristics"] = dll_chars
            info["dll_characteristics_flags"] = _flags(dll_chars, PE_DLL_CHARACTERISTICS)
            num_rva = blob.unpack("<I", opt_off + (108 if pe64 else 92))[0]  # NumberOfRvaAndSizes
            n_dd = min(num_rva, IMAGE_NUMBEROF_DIRECTORY_ENTRIES, (opt_size - dd_off) // 8)
            dirs = [blob.unpack("<II", opt_off + dd_off + 8 * i) for i in range(n_dd)]

    sections: list[dict[str, Any]] = []
    sec_off = opt_off + opt_size
    for i in range(min(nsec, MAX_PE_SECTIONS)):
        try:
            (name, vsize, va, raw_size, raw_ptr, _relp, _linep, _nrel, _nline,
             schars) = blob.unpack("<8sIIIIIIHHI", sec_off + 40 * i)
        except ParseError as ex:
            errors.append(f"section header {i}: {ex}")
            break
        sections.append({"name": name.rstrip(b"\0").decode("ascii", errors="backslashreplace"),
                         "virtual_address": va, "virtual_size": vsize, "raw_offset": raw_ptr,
                         "raw_size": raw_size, "characteristics": schars})
    info["sections"] = sections

    imports: list[str] = []
    delay_imports: list[str] = []
    if len(dirs) > DIR_IMPORT and dirs[DIR_IMPORT][0]:
        imports = _pe_dll_names(blob, dirs[DIR_IMPORT][0], sections, size_of_headers, *IMPORT_DESCRIPTOR,
                                image_base, False, errors)
    if len(dirs) > DIR_DELAY_IMPORT and dirs[DIR_DELAY_IMPORT][0]:
        delay_imports = _pe_dll_names(blob, dirs[DIR_DELAY_IMPORT][0], sections, size_of_headers,
                                      *DELAYLOAD_DESCRIPTOR, image_base, True, errors)
    info["imports"] = imports
    info["delay_imports"] = delay_imports
    info["clr"] = bool(len(dirs) > DIR_CLR and dirs[DIR_CLR][0])


# =============================================================================================
# Format identification. Magic table + the public source documenting each signature.
# =============================================================================================
# (offset, magic, format, category, description)
SIMPLE_MAGICS: list[tuple[int, bytes, str, str, str]] = [
    # ZIP local file header / empty-archive EOCD / spanning marker: PKWARE APPNOTE.TXT 4.3.7, 4.3.16, 8.5.3
    (0, b"PK\x03\x04", "zip", "archive", "ZIP archive"),
    (0, b"PK\x05\x06", "zip", "archive", "ZIP archive (empty)"),
    (0, b"PK\x07\x08", "zip", "archive", "ZIP archive (spanned)"),
    # 7z SignatureHeader 37 7A BC AF 27 1C: 7-Zip source DOC/7zFormat.txt
    (0, b"7z\xbc\xaf\x27\x1c", "7z", "archive", "7-Zip archive"),
    # RAR 5.0 signature 52 61 72 21 1A 07 01 00 and RAR 1.5-4.x 52 61 72 21 1A 07 00:
    # RARLAB "RAR 5.0 archive format" technote (rarlab.com/technote.htm)
    (0, b"Rar!\x1a\x07\x01\x00", "rar5", "archive", "RAR 5.x archive"),
    (0, b"Rar!\x1a\x07\x00", "rar4", "archive", "RAR 1.5-4.x archive"),
    # gzip ID1=0x1F ID2=0x8B CM=8 (deflate): RFC 1952 section 2.3.1
    (0, b"\x1f\x8b\x08", "gzip", "compressed", "gzip stream"),
    # Zstandard frame Magic_Number 0xFD2FB528 (little-endian on disk): RFC 8878 section 3.1.1
    (0, b"\x28\xb5\x2f\xfd", "zstd", "compressed", "Zstandard frame"),
    # LZ4 frame magic 0x184D2204 (little-endian): lz4 repository doc/lz4_Frame_format.md
    (0, b"\x04\x22\x4d\x18", "lz4", "compressed", "LZ4 frame"),
    # xz Header Magic Bytes FD 37 7A 58 5A 00: "The .xz File Format" 1.2.0 section 2.1.1.1 (tukaani.org)
    (0, b"\xfd7zXZ\x00", "xz", "compressed", "xz container"),
    # PNG signature 89 50 4E 47 0D 0A 1A 0A: W3C PNG specification section 5.2 / RFC 2083
    (0, b"\x89PNG\r\n\x1a\n", "png", "image", "PNG image"),
    # JPEG SOI marker FF D8 followed by another marker (FF): ITU-T T.81 Annex B
    (0, b"\xff\xd8\xff", "jpeg", "image", "JPEG image"),
    # Ogg page capture_pattern "OggS": RFC 3533 section 6
    (0, b"OggS", "ogg", "audio", "Ogg bitstream (usually Vorbis/Opus audio)"),
    # FLAC stream marker "fLaC": RFC 9639 section 8
    (0, b"fLaC", "flac", "audio", "FLAC audio"),
]
RIFF_FORMS = {  # RIFF form types: Microsoft "Multimedia Programming Interface and Data Specifications 1.0";
    # WebP: Google "WebP Container Specification" (developers.google.com/speed/webp/docs/riff_container)
    b"WAVE": ("riff-wave", "audio", "RIFF WAVE audio"),
    b"WEBP": ("riff-webp", "image", "RIFF WebP image"),
    b"AVI ": ("riff-avi", "video", "RIFF AVI video"),
}


def _printable_char(b: int) -> bool:
    return 0x20 < b < 0x7F


def identify(head: bytes, size: int, blob: Blob) -> dict[str, Any]:
    """Classify a file from its first bytes (`head`, up to 1 MiB) with bounds-checked deeper reads."""
    r: dict[str, Any] = {"format": "unknown", "category": "unknown", "detail": "unrecognized binary"}
    if size == 0:
        return {"format": "empty", "category": "empty", "detail": "empty file"}

    # Xbox XVD: a 0x200-byte RSA signature is followed by the ASCII magic "msft-xvd" at 0x200.
    # Source: open-source xvdtool (github.com/emoose/xvdtool) XVD header definition. Checked first
    # because the signature bytes at offset 0 are arbitrary.
    if head[0x200:0x208] == b"msft-xvd":
        return {"format": "xvd", "category": "container", "detail": "Xbox virtual disk (XVD/XVC)"}

    # ELF: e_ident[EI_MAG0..3] = 7F 'E' 'L' 'F' (System V gABI, "ELF Identification").
    if head[:4] == b"\x7fELF":
        r = {"format": "elf", "category": "executable", "detail": "ELF image"}
        try:
            r["elf"] = parse_elf(blob)
            el = r["elf"]
            r["detail"] = f"{el['class']} {el['endianness']}-endian {el['machine']} {el['type']}"
        except ParseError as ex:
            r["parse_error"] = str(ex)
        return r

    # MZ (IMAGE_DOS_SIGNATURE 0x5A4D) then "PE\0\0" (IMAGE_NT_SIGNATURE) at e_lfanew: PE/COFF spec.
    if head[:2] == b"MZ" and size >= 0x40:
        try:
            fmt, info = parse_pe(blob)
        except ParseError as ex:
            return {"format": "mz", "category": "executable", "detail": "MZ executable (unparseable)",
                    "parse_error": str(ex)}
        if fmt == "pe":
            kind = "DLL" if info["is_dll"] else "EXE"
            detail = f"{info['kind']} {info['machine']} {kind}"
            if "subsystem" in info:
                detail += f" subsystem={info['subsystem']}"
            return {"format": "pe", "category": "executable", "detail": detail, "pe": info}
        return {"format": "mz", "category": "executable", "detail": "DOS MZ executable (no PE header)", "mz": info}

    # PS4/PS5 SELF container magic 4F 15 3D 1D: publicly documented SELF header
    # (psdevwiki.com, "SELF File Format"). Contents are signed/encrypted; never decrypted here.
    if head[:4] == b"\x4f\x15\x3d\x1d":
        return {"format": "self", "category": "container", "detail": "SELF container (signed/encrypted)"}

    # PKG magic 7F 43 4E 54 ("\x7FCNT"): publicly documented PKG header (psdevwiki.com, "PKG files").
    if head[:4] == b"\x7fCNT":
        return {"format": "pkg", "category": "container", "detail": "PKG package container"}

    for off, magic, fmt, cat, desc in SIMPLE_MAGICS:
        if head[off:off + len(magic)] == magic:
            return {"format": fmt, "category": cat, "detail": desc}

    # Zstandard skippable frame magic 0x184D2A50..0x184D2A5F (little-endian): RFC 8878 section 3.1.2.
    if len(head) >= 4 and head[1:4] == b"\x2a\x4d\x18" and (head[0] & 0xF0) == 0x50:
        return {"format": "zstd", "category": "compressed", "detail": "Zstandard skippable frame"}

    # DDS: dwMagic "DDS " then DDS_HEADER (124 bytes); ddspf.dwFourCC at file offset 84, DX10 extension
    # header (DDS_HEADER_DXT10.dxgiFormat) at 128. Source: Microsoft Learn, "DDS_HEADER structure".
    if head[:4] == b"DDS ":
        r = {"format": "dds", "category": "texture", "detail": "DirectDraw Surface texture"}
        if len(head) >= 128:
            height, width = struct.unpack_from("<II", head, 12)
            mips = struct.unpack_from("<I", head, 28)[0]
            fourcc = head[84:88]
            dds: dict[str, Any] = {"width": width, "height": height, "mip_count": mips,
                                   "fourcc": fourcc.decode("latin-1") if all(_printable_char(b) or b == 0x20 for b in fourcc) else fourcc.hex()}
            if fourcc == b"DX10" and len(head) >= 132:
                dds["dxgi_format"] = struct.unpack_from("<I", head, 128)[0]
            r["dds"] = dds
            r["detail"] += f" {width}x{height}"
        return r

    # RIFF container: "RIFF" + little-endian size + 4-byte form type.
    if head[:4] == b"RIFF" and len(head) >= 12:
        form = head[8:12]
        if form in RIFF_FORMS:
            fmt, cat, desc = RIFF_FORMS[form]
            return {"format": fmt, "category": cat, "detail": desc}
        return {"format": "riff", "category": "media", "detail": f"RIFF container form {form!r}"}

    # Bink video: "BIK" (Bink 1) or "KB2" (Bink 2) + a revision character. Public reference:
    # FFmpeg libavformat/bink.c probe().
    if head[:3] in (b"BIK", b"KB2") and len(head) >= 4 and _printable_char(head[3]):
        gen = "1" if head[:3] == b"BIK" else "2"
        return {"format": f"bink{gen}", "category": "video", "detail": f"Bink {gen} video (revision {chr(head[3])})",
                "bink_revision": chr(head[3])}

    # Generic RPF archive: ASCII "RPF" + one version character at offset 0. Only the version char is
    # recorded; the archive is neither parsed nor unpacked (title-agnostic tooling).
    if head[:3] == b"RPF" and len(head) >= 4 and _printable_char(head[3]):
        return {"format": "rpf", "category": "archive", "detail": f"RPF archive (version char {chr(head[3])!r})",
                "rpf_version": chr(head[3])}

    text = _classify_text(head, size, blob)
    if text is not None:
        return text
    return r


_XML_START = re.compile(r"<(?:\?xml|!--|!DOCTYPE|[A-Za-z_][\w.:-]*[\s/>])")


def _classify_text(head: bytes, size: int, blob: Blob) -> dict[str, Any] | None:
    """JSON / XML / text heuristics on the first 64 KiB. Returns None for binary content."""
    probe = head[:TEXT_PROBE]
    truncated = size > len(probe)
    if probe.startswith(b"\xef\xbb\xbf"):
        enc, text = "utf-8-bom", probe[3:].decode("utf-8", errors="replace")
    elif probe.startswith((b"\xff\xfe", b"\xfe\xff")):
        enc = "utf-16"
        body = probe[: len(probe) - (len(probe) % 2)]
        text = body.decode("utf-16", errors="replace")
    else:
        if b"\x00" in probe:
            return None
        try:
            text, enc = probe.decode("utf-8"), "utf-8"
        except UnicodeDecodeError as ex:
            if truncated and ex.start >= len(probe) - 3:  # multi-byte sequence cut by the probe window
                text, enc = probe[: ex.start].decode("utf-8", errors="replace"), "utf-8"
            else:
                text, enc = probe.decode("latin-1"), "latin-1"
    if not text:
        return None
    bad = sum(1 for ch in text if (ord(ch) < 32 and ch not in "\t\n\r\f\v\x1b") or ord(ch) == 0x7F)
    if bad / len(text) > 0.01:
        return None

    stripped = text.lstrip()
    if stripped[:1] in ("{", "["):
        if size <= JSON_FULL_PARSE_LIMIT:
            try:
                raw = blob.read(0, size)
                json.loads(raw.decode("utf-8-sig") if enc != "utf-16" else raw.decode("utf-16"))
                return {"format": "json", "category": "text", "detail": "JSON document", "text_encoding": enc}
            except RecursionError:
                # e.g. "[[[[...]]]]" nested deeper than the decoder's recursion limit: still JSON-shaped,
                # and it must not abort the inventory (RecursionError is not a ValueError).
                return {"format": "json", "category": "text", "detail": "JSON-like (nesting too deep to validate)",
                        "text_encoding": enc}
            except (ValueError, ParseError):
                pass
        else:
            return {"format": "json", "category": "text", "detail": "JSON-like (too large to validate)",
                    "text_encoding": enc}
    if _XML_START.match(stripped):
        low = stripped[:512].lower()
        if "<!doctype html" in low or low.startswith("<html"):
            return {"format": "html", "category": "text", "detail": "HTML document", "text_encoding": enc}
        return {"format": "xml", "category": "text", "detail": "XML document", "text_encoding": enc}
    return {"format": "text", "category": "text", "detail": "text", "text_encoding": enc}


def _mid_sample_offset(size: int) -> int | None:
    if size <= 2 * ENTROPY_SAMPLE:
        return None
    return max(ENTROPY_SAMPLE, (size // 2 - ENTROPY_SAMPLE // 2)) & ~0xFFF


def analyze(f: BinaryIO, size: int, head: bytes, mid: bytes) -> dict[str, Any]:
    blob = Blob(f, size)
    try:
        a = identify(head, size, blob)
    except Exception as ex:  # noqa: BLE001 - one hostile file must never abort a 100+ GB inventory
        a = {"format": "unknown", "category": "unknown", "detail": "identification failed",
             "analysis_error": f"{type(ex).__name__}: {ex}"[:300]}
    e_head = shannon_entropy(head)
    e_mid = shannon_entropy(mid) if mid else None
    if size == 0:
        label = "empty"
    elif max(e_head, e_mid or 0.0) >= HIGH_ENTROPY_BITS:
        label = "compressed-or-encrypted"
    else:
        label = "plaintext"  # i.e. neither compressed nor encrypted (may still be structured binary)
    a["entropy"] = {"head": round(e_head, 4), "mid": None if e_mid is None else round(e_mid, 4), "label": label}
    a["encrypted_container"] = a["format"] in CONTAINER_NOTES
    notes = []
    if a["format"] in CONTAINER_NOTES:
        notes.append(CONTAINER_NOTES[a["format"]])
    if a["format"] == "unknown" and label == "compressed-or-encrypted":
        notes.append("high-entropy data of unknown format (compressed or encrypted)")
    a["notes"] = notes
    return a


# =============================================================================================
# Worker (runs in a ProcessPoolExecutor child; must stay a picklable top-level function)
# =============================================================================================
def process_file(job: tuple[str, int, bool]) -> dict[str, Any]:
    """Hash (optionally) and analyze one file in a single streaming pass. Read-only."""
    abspath, size, need_hash = job
    out: dict[str, Any] = {"sha256": None, "analysis": None, "error": None, "bytes_read": 0}
    mid_start = _mid_sample_offset(size)
    try:
        with open(abspath, "rb") as f:
            head_parts: list[bytes] = []
            mid_parts: list[bytes] = []
            if need_hash:
                h = hashlib.sha256()
                buf = bytearray(min(HASH_CHUNK, max(size, 1)))
                mv = memoryview(buf)
                pos = 0
                while True:
                    n = f.readinto(buf)
                    if not n:
                        break
                    chunk = mv[:n]
                    h.update(chunk)
                    if pos < ENTROPY_SAMPLE:
                        head_parts.append(bytes(chunk[: min(n, ENTROPY_SAMPLE - pos)]))
                    if mid_start is not None:
                        lo, hi = max(pos, mid_start), min(pos + n, mid_start + ENTROPY_SAMPLE)
                        if lo < hi:
                            mid_parts.append(bytes(chunk[lo - pos: hi - pos]))
                    pos += n
                out["bytes_read"] = pos
                if pos != size:
                    out["error"] = f"file size changed while reading ({size} -> {pos} bytes)"
                    return out
                out["sha256"] = h.hexdigest()
                head, mid = b"".join(head_parts), b"".join(mid_parts)
            else:
                head = f.read(min(size, ENTROPY_SAMPLE))  # sized reads: read(n) preallocates n bytes
                mid = b""
                if mid_start is not None:
                    f.seek(mid_start)
                    mid = f.read(min(size - mid_start, ENTROPY_SAMPLE))
                out["bytes_read"] = len(head) + len(mid)
            out["analysis"] = analyze(f, size, head, mid)
    except OSError as ex:
        out["error"] = f"{type(ex).__name__}: {ex}"
    return out


# =============================================================================================
# Walk, cache, verify
# =============================================================================================
@dataclass(slots=True)
class FileEntry:
    relpath: str
    abspath: str
    size: int
    mtime_ns: int


def walk_tree(root: Path, exclude: list[Path]) -> tuple[list[FileEntry], dict[str, list[str]]]:
    """Deterministic walk (entries sorted by name). Symlinks/junctions are never followed."""
    files: list[FileEntry] = []
    skipped: dict[str, list[str]] = {"symlinks": [], "special": [], "errors": []}
    excl = {os.path.normcase(str(p)) for p in exclude}
    stack: list[tuple[str, str]] = [(str(root), "")]
    while stack:
        abs_dir, rel_dir = stack.pop()
        try:
            with os.scandir(abs_dir) as it:
                entries = sorted(it, key=lambda d: d.name)
        except OSError as ex:
            skipped["errors"].append(f"{rel_dir or '.'}: {ex}")
            continue
        subdirs: list[tuple[str, str]] = []
        for de in entries:
            rel = f"{rel_dir}/{de.name}" if rel_dir else de.name
            try:
                if de.is_symlink() or de.is_junction():
                    skipped["symlinks"].append(rel)
                elif de.is_dir(follow_symlinks=False):
                    if os.path.normcase(de.path) not in excl:
                        subdirs.append((de.path, rel))
                elif de.is_file(follow_symlinks=False):
                    st = de.stat(follow_symlinks=False)
                    files.append(FileEntry(rel, de.path, st.st_size, st.st_mtime_ns))
                else:
                    skipped["special"].append(rel)
            except OSError as ex:
                skipped["errors"].append(f"{rel}: {ex}")
        stack.extend(reversed(subdirs))
    files.sort(key=lambda e: e.relpath)
    return files, skipped


class HashCache:
    """Resumable cache: relpath -> {size, mtime_ns, sha256, analysis_version, analysis}."""

    def __init__(self, path: Path, root: Path) -> None:
        self.path = path
        self.root = str(root)
        self.entries: dict[str, dict[str, Any]] = {}
        self.dirty = False
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
            if (data.get("schema") == CACHE_SCHEMA and data.get("root") == self.root
                    and isinstance(data.get("entries"), dict)):
                self.entries = data["entries"]
        except (OSError, ValueError):
            pass

    def lookup(self, e: FileEntry) -> dict[str, Any] | None:
        rec = self.entries.get(e.relpath)
        if (isinstance(rec, dict) and rec.get("size") == e.size and rec.get("mtime_ns") == e.mtime_ns
                and isinstance(rec.get("sha256"), str) and len(rec["sha256"]) == 64):
            return rec
        return None

    def store(self, e: FileEntry, sha256: str, analysis: dict[str, Any]) -> None:
        self.entries[e.relpath] = {"size": e.size, "mtime_ns": e.mtime_ns, "sha256": sha256,
                                   "analysis_version": ANALYSIS_VERSION, "analysis": analysis}
        self.dirty = True

    def prune(self, keep: set[str]) -> None:
        stale = [k for k in self.entries if k not in keep]
        for k in stale:
            del self.entries[k]
        self.dirty = self.dirty or bool(stale)

    def save(self) -> None:
        if not self.dirty:
            return
        atomic_write_text(self.path, json.dumps({"schema": CACHE_SCHEMA, "tool_version": TOOL_VERSION,
                                                 "root": self.root, "entries": self.entries},
                                                separators=(",", ":"), ensure_ascii=True))
        self.dirty = False


_SUMS_LINE = re.compile(r"^([0-9A-Fa-f]{64})\s+\*?(.+?)\s*$")


def _norm_rel(p: str) -> str:
    p = p.replace("\\", "/")
    while p.startswith("./"):
        p = p[2:]
    return p


def verify_sums(sums_path: Path, records: list[dict[str, Any]]) -> dict[str, Any]:
    by_rel = {r["relpath"]: r for r in records}
    by_rel_ci = {r["relpath"].casefold(): r for r in records}
    res: dict[str, Any] = {"file": str(sums_path), "ok": [], "mismatch": [], "missing": [], "malformed": []}
    with open(sums_path, encoding="utf-8-sig", errors="replace") as fh:
        for lineno, line in enumerate(fh, 1):
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            m = _SUMS_LINE.match(s)
            if not m:
                res["malformed"].append({"line": lineno, "text": s[:200]})
                continue
            want, rel = m.group(1).lower(), _norm_rel(m.group(2))
            rec = by_rel.get(rel) or by_rel_ci.get(rel.casefold())
            if rec is None:
                res["missing"].append({"relpath": rel, "expected": want})
            elif rec.get("sha256") != want:
                res["mismatch"].append({"relpath": rel, "expected": want, "actual": rec.get("sha256")})
            else:
                res["ok"].append(rel)
    res["counts"] = {k: len(res[k]) for k in ("ok", "mismatch", "missing", "malformed")}
    return res


# =============================================================================================
# Reports
# =============================================================================================
def _module_entry(r: dict[str, Any]) -> dict[str, Any]:
    m = {"relpath": r["relpath"], "sha256": r["sha256"], "size": r["size"], "format": r["format"],
         "detail": r["detail"]}
    for k in ("elf", "pe", "mz", "parse_error"):
        if k in r:
            m[k] = r[k]
    return m


def build_summary_md(manifest: dict[str, Any], verify: dict[str, Any] | None) -> str:
    recs: list[dict[str, Any]] = manifest["files"]
    st = manifest["stats"]
    d = manifest["defender"]
    L: list[str] = []
    L.append("# Dump inventory summary\n")
    L.append(f"- Generated: {manifest['generated_at']} by ingest_dump {TOOL_VERSION}")
    L.append(f"- Input root: `{manifest['root']}` (read-only; nothing under it was modified)")
    if d.get("status") == "skipped":
        L.append("- Defender: skipped (--no-defender)")
    else:
        L.append(f"- Defender: {d.get('status')} (MpCmdRun exit code {d.get('exit_code')})")
    L.append(f"- Files: {st['files']} totalling {human_size(st['total_bytes'])} ({st['total_bytes']} bytes); "
             f"hashed this run: {st['hashed_files']}, cache hits: {st['cache_hits']}, "
             f"unreadable: {st['errors']}, symlinks/junctions skipped: {st['symlinks_skipped']}")
    L.append("")

    L.append("## Files per type\n")
    L.append("| format | category | files | total size |")
    L.append("|---|---|---:|---:|")
    agg: dict[tuple[str, str], list[int]] = defaultdict(lambda: [0, 0])
    for r in recs:
        k = (r.get("format", "error"), r.get("category", "error"))
        agg[k][0] += 1
        agg[k][1] += r["size"]
    for (fmt, cat), (n, sz) in sorted(agg.items(), key=lambda kv: (-kv[1][1], kv[0])):
        L.append(f"| {fmt} | {cat} | {n} | {human_size(sz)} |")
    L.append("")

    mods = [r for r in recs if r.get("format") in ("elf", "pe")]
    L.append(f"## Executable modules (ELF/PE): {len(mods)}\n")
    if mods:
        L.append("| path | detail | dependencies |")
        L.append("|---|---|---|")
        for r in mods[:100]:
            deps = (r.get("elf") or {}).get("needed") or (r.get("pe") or {}).get("imports") or []
            dep_s = ", ".join(deps[:8]) + (f" (+{len(deps) - 8})" if len(deps) > 8 else "")
            L.append(f"| `{r['relpath']}` | {r['detail']} | {dep_s} |")
        if len(mods) > 100:
            L.append(f"\n... {len(mods) - 100} more in modules.json")
    L.append("")

    enc = [r for r in recs if r.get("encrypted_container")]
    L.append(f"## Encrypted / protected containers detected: {len(enc)}\n")
    for fmt in sorted({r["format"] for r in enc}):
        L.append(f"- **{fmt}**: {CONTAINER_NOTES[fmt]}")
    for r in enc[:100]:
        L.append(f"  - `{r['relpath']}` ({human_size(r['size'])})")
    hi = [r for r in recs if r.get("format") == "unknown" and r.get("entropy", {}).get("label") == "compressed-or-encrypted"]
    L.append(f"\nHigh-entropy files of unknown format (compressed or encrypted): {len(hi)}")
    for r in hi[:50]:
        L.append(f"  - `{r['relpath']}` ({human_size(r['size'])}, head entropy {r['entropy']['head']:.3f})")
    L.append("")

    groups: dict[str, list[dict[str, Any]]] = defaultdict(list)
    for r in recs:
        if r.get("sha256") and r["size"] > 0:
            groups[r["sha256"]].append(r)
    dups = sorted((g for g in groups.values() if len(g) > 1), key=lambda g: -g[0]["size"] * (len(g) - 1))
    wasted = sum(g[0]["size"] * (len(g) - 1) for g in dups)
    L.append(f"## Duplicates by hash: {len(dups)} groups, {human_size(wasted)} redundant\n")
    for g in dups[:50]:
        L.append(f"- `{g[0]['sha256'][:16]}` {human_size(g[0]['size'])} x{len(g)}: "
                 + ", ".join(f"`{r['relpath']}`" for r in g[:6]) + (" ..." if len(g) > 6 else ""))
    L.append("")

    L.append("## Largest files\n")
    L.append("| path | size | format |")
    L.append("|---|---:|---|")
    for r in sorted(recs, key=lambda r: (-r["size"], r["relpath"]))[:25]:
        L.append(f"| `{r['relpath']}` | {human_size(r['size'])} | {r.get('format', 'error')} |")
    L.append("")

    if verify is not None:
        c = verify["counts"]
        L.append(f"## Verification against `{verify['file']}`\n")
        L.append(f"OK {c['ok']}, MISMATCH {c['mismatch']}, MISSING {c['missing']}, malformed lines {c['malformed']}\n")
        for m in verify["mismatch"][:100]:
            L.append(f"- MISMATCH `{m['relpath']}`")
        for m in verify["missing"][:100]:
            L.append(f"- MISSING `{m['relpath']}`")
        L.append("")

    errs = [r for r in recs if r.get("error")]
    if errs:
        L.append(f"## Unreadable files: {len(errs)}\n")
        for r in errs[:100]:
            L.append(f"- `{r['relpath']}`: {r['error']}")
        L.append("")
    return "\n".join(L)


# =============================================================================================
# Main
# =============================================================================================
def parse_args(argv: list[str] | None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Read-only, title-agnostic dump inventory.")
    ap.add_argument("--root", default=str(DEFAULT_INPUT), help="input tree (default: dumps/raw)")
    ap.add_argument("--out", default=str(DEFAULT_OUTPUT), help="output directory (default: dumps/analysis)")
    ap.add_argument("--no-defender", action="store_true", help="skip the Windows Defender scan")
    ap.add_argument("--defender-exe", default=str(DEFAULT_DEFENDER), help="MpCmdRun.exe path (tests: a .py stand-in)")
    ap.add_argument("--defender-timeout", type=int, default=6 * 3600, help="seconds")
    ap.add_argument("--verify", metavar="SHA256SUMS", help="file with '<hex>  <relpath>' lines")
    ap.add_argument("--workers", type=int, default=0, help="hash workers (default min(4, cpu))")
    ap.add_argument("--progress-every", type=int, default=500, help="progress line every N files")
    ap.add_argument("--rehash", action="store_true", help="ignore the hash cache")
    return ap.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    _configure_stdio()
    args = parse_args(argv)
    root = Path(args.root).resolve()
    out = Path(args.out).resolve()
    if not root.is_dir():
        print(f"ingest_dump: input root does not exist or is not a directory: {root}", file=sys.stderr)
        return 2
    if out == root or out.is_relative_to(root):
        print(f"ingest_dump: refusing to write outputs inside the input root ({out}); the input tree must "
              "never be modified - choose another --out", file=sys.stderr)
        return 2
    if args.verify and not Path(args.verify).is_file():
        print(f"ingest_dump: --verify file not found: {args.verify}", file=sys.stderr)
        return 2

    # ---- (a) Defender ----
    if args.no_defender:
        defender: dict[str, Any] = {"status": "skipped", "exit_code": None}
    else:
        print(f"[ingest_dump] Defender custom scan of {root} ...", file=sys.stderr, flush=True)
        defender = run_defender(Path(args.defender_exe), root, args.defender_timeout)
        if defender["status"] == "threat":
            print("ingest_dump: ABORTED - Windows Defender reported a threat or a scan error for the input "
                  "tree (MpCmdRun exit code 2). Nothing was hashed or written. Review the Defender "
                  "history (Windows Security > Protection history) before continuing.", file=sys.stderr)
            return 2
        if defender["status"] != "clean":
            print(f"ingest_dump: WARNING - Defender scan status '{defender['status']}' "
                  f"(exit code {defender.get('exit_code')}); continuing.", file=sys.stderr)

    # ---- (b) walk + hash + analyze ----
    t0 = time.monotonic()
    files, skipped = walk_tree(root, exclude=[out])
    total = len(files)
    print(f"[ingest_dump] {total} files ({human_size(sum(f.size for f in files))}) under {root}",
          file=sys.stderr, flush=True)
    out.mkdir(parents=True, exist_ok=True)
    cache = HashCache(out / "hashcache.json", root)
    if args.rehash:
        cache.entries = {}

    records: list[dict[str, Any] | None] = [None] * total
    jobs: list[tuple[int, bool]] = []
    cache_hits = 0
    for i, e in enumerate(files):
        c = cache.lookup(e)
        if c is not None and c.get("analysis_version") == ANALYSIS_VERSION and isinstance(c.get("analysis"), dict):
            records[i] = {"relpath": e.relpath, "size": e.size, "mtime_ns": e.mtime_ns,
                          "sha256": c["sha256"], **c["analysis"]}
            cache_hits += 1
        else:
            jobs.append((i, c is None))  # hash only when no valid cached hash exists

    hashed = errors = 0
    bytes_read = 0
    done = cache_hits
    last_save = time.monotonic()
    workers = args.workers if args.workers > 0 else min(4, os.cpu_count() or 1)

    def accept(i: int, need_hash: bool, res: dict[str, Any]) -> None:
        nonlocal hashed, errors, bytes_read, done, last_save
        e = files[i]
        bytes_read += res.get("bytes_read", 0)
        done += 1
        if res.get("error") or res.get("analysis") is None:
            errors += 1
            records[i] = {"relpath": e.relpath, "size": e.size, "mtime_ns": e.mtime_ns, "sha256": None,
                          "format": "error", "category": "error", "detail": "unreadable",
                          "error": res.get("error") or "analysis failed"}
        else:
            sha = res["sha256"] if need_hash else cache.entries[e.relpath]["sha256"]
            hashed += 1 if need_hash else 0
            cache.store(e, sha, res["analysis"])
            records[i] = {"relpath": e.relpath, "size": e.size, "mtime_ns": e.mtime_ns, "sha256": sha,
                          **res["analysis"]}
        if args.progress_every > 0 and done % args.progress_every == 0:
            el = max(time.monotonic() - t0, 1e-6)
            print(f"[ingest_dump] {done}/{total} files, {human_size(bytes_read)} read "
                  f"({human_size(bytes_read / el)}/s), cache hits {cache_hits}", file=sys.stderr, flush=True)
        if time.monotonic() - last_save > CACHE_SAVE_INTERVAL_S:
            cache.save()
            last_save = time.monotonic()

    try:
        if workers <= 1 or len(jobs) <= 1:
            for i, need_hash in jobs:
                accept(i, need_hash, process_file((files[i].abspath, files[i].size, need_hash)))
        else:
            # Bounded in-flight window keeps memory flat on trees with millions of files.
            window = workers * 4
            pending: dict[cf.Future[dict[str, Any]], tuple[int, bool]] = {}
            it = iter(jobs)
            with cf.ProcessPoolExecutor(max_workers=workers) as ex:
                while True:
                    while len(pending) < window:
                        nxt = next(it, None)
                        if nxt is None:
                            break
                        i, need_hash = nxt
                        pending[ex.submit(process_file, (files[i].abspath, files[i].size, need_hash))] = nxt
                    if not pending:
                        break
                    finished, _ = cf.wait(pending, return_when=cf.FIRST_COMPLETED)
                    for fut in finished:
                        i, need_hash = pending.pop(fut)
                        accept(i, need_hash, fut.result())
    finally:
        cache.save()  # resumable: whatever was hashed so far survives an interruption

    final: list[dict[str, Any]] = [r for r in records if r is not None]
    cache.prune({e.relpath for e in files})
    cache.save()

    # ---- (c) verify ----
    verify = verify_sums(Path(args.verify), final) if args.verify else None

    # ---- (g) outputs ----
    stats = {"files": total, "total_bytes": sum(e.size for e in files), "hashed_files": hashed,
             "cache_hits": cache_hits, "reanalyzed_from_cached_hash": sum(1 for _, nh in jobs if not nh),
             "errors": errors, "bytes_read": bytes_read, "symlinks_skipped": len(skipped["symlinks"]),
             "special_skipped": len(skipped["special"]), "walk_errors": len(skipped["errors"]),
             "elapsed_s": round(time.monotonic() - t0, 3), "workers": workers}
    fmt_counts = Counter(r.get("format", "error") for r in final)
    manifest: dict[str, Any] = {
        "schema": MANIFEST_SCHEMA, "tool": "ingest_dump", "tool_version": TOOL_VERSION,
        "analysis_version": ANALYSIS_VERSION, "generated_at": utc_now(), "root": str(root),
        "defender": defender, "stats": stats, "format_counts": dict(sorted(fmt_counts.items())),
        "skipped": skipped, "files": final,
    }
    if verify is not None:
        manifest["verify"] = verify
    modules = {
        "schema": MODULES_SCHEMA, "generated_at": manifest["generated_at"], "root": str(root),
        "modules": [_module_entry(r) for r in final if r.get("format") in ("elf", "pe")],
        "encrypted_containers_not_analyzed": [
            {"relpath": r["relpath"], "sha256": r["sha256"], "size": r["size"], "format": r["format"],
             "note": CONTAINER_NOTES[r["format"]]} for r in final if r.get("encrypted_container")],
    }
    atomic_write_text(out / "manifest.json", json.dumps(manifest, indent=1, ensure_ascii=True))
    atomic_write_text(out / "modules.json", json.dumps(modules, indent=1, ensure_ascii=True))
    atomic_write_text(out / "SUMMARY.md", build_summary_md(manifest, verify))

    print(f"[ingest_dump] done: {total} files, hashed {hashed}, cache hits {cache_hits}, errors {errors}, "
          f"{len(modules['modules'])} executable modules, "
          f"{len(modules['encrypted_containers_not_analyzed'])} encrypted containers -> {out}", file=sys.stderr)
    if verify is not None:
        c = verify["counts"]
        for m in verify["mismatch"]:
            print(f"MISMATCH {m['relpath']}")
        for m in verify["missing"]:
            print(f"MISSING  {m['relpath']}")
        print(f"verify: OK {c['ok']}  MISMATCH {c['mismatch']}  MISSING {c['missing']}  malformed {c['malformed']}")
        if c["mismatch"] or c["missing"] or c["malformed"]:
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
