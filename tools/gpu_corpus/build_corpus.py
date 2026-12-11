#!/usr/bin/env python3
"""build_corpus -- reproducible gfx1030 wave32 code-object corpus for Track B2 (stdlib only).

Inputs (all original code, tests/gpu_corpus/):
  kernels/*.cl        OpenCL C 2.0 kernels, one kernel per file, kernel name == file stem
  vi_amdgcn.h         shim: the ONLY functions kernels may call; each maps to a compiler builtin
  corpus_spec.json    launch configuration, argument kinds/values, input generators, expectations
  ref/<k>.h           header-only C++ references (not read by this tool)

Outputs (committed, tests/gpu_corpus/out/):
  <k>.o (ET_REL) or <k>.hsaco (ET_DYN, only when ld.lld-18 exists in WSL), <k>.s (llvm-objdump-18),
  <k>.notes.txt (llvm-readobj-18 --notes --symbols --sections), manifest.json

Modes:
  --check  (default) hermetic, no WSL: verify every hash in out/manifest.json, the kernel set, that
           every manifest path stays inside the corpus and that out/ holds nothing stale.
           Exit 0 ok, 1 mismatch.
  --probe  needs WSL: compile one tiny kernel per candidate builtin and per extra flag, print results.
  --build  needs WSL: probe, compile every surviving kernel TWICE in separate staging directories,
           assert byte-identical outputs, validate them (zero undefined symbols, no s_setpc/s_swappc/
           s_getpc, s_endpgm, wave32, metadata == spec), then rewrite out/.

Toolchain (verified in STATE.md, "Track B2"): WSL Ubuntu clang-18 / llvm-objdump-18 / llvm-readobj-18:
  clang-18 -x cl -cl-std=CL2.0 -target amdgcn-amd-amdhsa -mcpu=gfx1030 -nogpulib -O3 -c k.cl
Every extra flag is probed: -mcode-object-version=5 is REQUIRED (the B2 code-object parser targets
v5), -mno-wavefrontsize64 is optional (if rejected, wave32 evidence is the kernel descriptor bit).

Privacy: every WSL command runs with its working directory set to a staging directory and only
relative file names, so no absolute path reaches the objects, listings or manifest; the manifest and
every text output are scanned for home/staging paths before anything is written.

Exit codes: 0 ok; 1 verification/contract failure; 2 usage or environment error (no WSL / tool).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

TOOL_VERSION = "1.0.0"
MANIFEST_SCHEMA = "vi.gpu_corpus.manifest/1"
SPEC_SCHEMA = "vi.gpu_corpus.spec/1"

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_CORPUS = ROOT / "tests" / "gpu_corpus"
OUT_DIRNAME = "out"
MANIFEST_NAME = "manifest.json"
KEEP_IN_OUT = {MANIFEST_NAME, ".gitattributes"}
MIN_KERNELS = 12                     # PHASE1_DESIGN b2_corpus: at least 12 kernels survive the probes

# ---- ELF constants. Source: WSL llvm-18-dev 1:18.1.3 /usr/include/llvm-18/llvm/BinaryFormat/ELF.h
# (line numbers there) and glibc /usr/include/elf.h for the Elf64_Ehdr/Elf64_Shdr/Elf64_Sym layouts.
ELF_MAGIC = b"\x7fELF"
EI_CLASS = 4                         # elf.h:119
EI_DATA = 5                          # elf.h:125
EI_OSABI = 7                         # ELF.h:55
EI_ABIVERSION = 8                    # ELF.h:56
ELFCLASS64 = 2                       # ELF.h:329
ELFDATA2LSB = 1                      # ELF.h:335
ET_REL = 1                           # ELF.h:116
ET_DYN = 3                           # ELF.h:118
EM_AMDGPU = 224                      # ELF.h:316, elf.h:355
ELFOSABI_AMDGPU_HSA = 64             # ELF.h:361
ELFABIVERSION_AMDGPU_HSA_V5 = 3      # ELF.h:378 (code object v5)
EF_AMDGPU_MACH = 0x0FF               # ELF.h:705
EF_AMDGPU_MACH_AMDGCN_GFX1030 = 0x036  # ELF.h:765
SHN_UNDEF = 0                        # ELF.h:1035
SHN_LORESERVE = 0xFF00               # ELF.h:1036
SHT_SYMTAB = 2                       # ELF.h:1051
SHT_DYNSYM = 11                      # ELF.h:1060
SHT_NOBITS = 8                       # ELF.h:1057
STT_FUNC = 2                         # System V gABI "Symbol Table"; the type is st_info & 0xF
ET_NAMES = {ET_REL: "ET_REL", ET_DYN: "ET_DYN"}
ELF64_EHDR_SIZE = 64                 # sizeof(Elf64_Ehdr)
ELF64_SHDR = struct.Struct("<IIQQQQIIQQ")  # Elf64_Shdr, 64 bytes
ELF64_SYM = struct.Struct("<IBBHQQ")       # Elf64_Sym, 24 bytes

# ---- Kernel descriptor. Source: /usr/include/llvm-18/llvm/Support/AMDHSAKernelDescriptor.h
KD_SIZE = 64                         # struct kernel_descriptor_t, :240-253 (last field ends at 64)
KD_GROUP_SEGMENT_FIXED_SIZE = 0      # :256
KD_PRIVATE_SEGMENT_FIXED_SIZE = 4    # :257
KD_KERNARG_SIZE = 8                  # :258
KD_KERNEL_CODE_PROPERTIES = 56       # :265 (uint16_t)
KCP_ENABLE_WAVEFRONT_SIZE32_BIT = 10  # :224 KERNEL_CODE_PROPERTY(ENABLE_WAVEFRONT_SIZE32, 10, 1)

# ---- Toolchain (STATE.md "Track B2": verified base command)
CLANG = "clang-18"
OBJDUMP = "llvm-objdump-18"
READOBJ = "llvm-readobj-18"
LLD = "ld.lld-18"
MCPU = "gfx1030"
TRIPLE = "amdgcn-amd-amdhsa"
BASE_FLAGS = ["-x", "cl", "-cl-std=CL2.0", "-target", TRIPLE, f"-mcpu={MCPU}", "-nogpulib", "-O3"]
SHIM_NAME = "vi_amdgcn.h"
SPEC_NAME = "corpus_spec.json"

# PC-relative control transfer / PC reads: the B2 IR rejects them (PHASE1_DESIGN.md b2_ir), so the
# corpus must contain none. s_swappc/s_setpc would also be the signature of a real call.
FORBIDDEN_MNEMONICS = ("s_swappc_b64", "s_setpc_b64", "s_getpc_b64")


@dataclass(frozen=True)
class FlagProbe:
    flag: str
    required: bool
    why: str


FLAG_PROBES = (
    FlagProbe("-mcode-object-version=5", True,
              "the B2 descriptor/metadata parser targets code object v5; rejection fails the build"),
    FlagProbe("-mno-wavefrontsize64", False,
              "pins wave32; if rejected it is dropped and the kernel descriptor's ENABLE_WAVEFRONT_SIZE32 "
              "bit is the wave32 evidence"),
)


@dataclass(frozen=True)
class BuiltinProbe:
    pid: str
    builtin: str
    macro: str | None          # -D<macro>=1 when the probe passes (None: no wrapper macro)
    body: str                  # kernel body; t = workitem id x, i = global const T*, o = global T*
    elem: str = "uint"
    expect: tuple[str, ...] = ()   # each regex must fullmatch some mnemonic in the probe disassembly
    forbid: tuple[str, ...] = ()   # no mnemonic may fullmatch these
    prelude: str = ""
    fatal: bool = False        # failure aborts the build (the references depend on it)


_T = "const uint t = __builtin_amdgcn_workitem_id_x();"
BUILTIN_PROBES = (
    BuiltinProbe("workitem_id_x", "__builtin_amdgcn_workitem_id_x", "VI_HAVE_WORKITEM_ID_X",
                 "o[__builtin_amdgcn_workitem_id_x()] = 1u;"),
    BuiltinProbe("workitem_id_y", "__builtin_amdgcn_workitem_id_y", "VI_HAVE_WORKITEM_ID_Y",
                 "o[__builtin_amdgcn_workitem_id_y()] = 1u;"),
    BuiltinProbe("workgroup_id_x", "__builtin_amdgcn_workgroup_id_x", "VI_HAVE_WORKGROUP_ID_X",
                 "o[__builtin_amdgcn_workgroup_id_x()] = 1u;"),
    BuiltinProbe("workgroup_id_y", "__builtin_amdgcn_workgroup_id_y", "VI_HAVE_WORKGROUP_ID_Y",
                 "o[__builtin_amdgcn_workgroup_id_y()] = 1u;"),
    BuiltinProbe("fmaf", "__builtin_fmaf", "VI_HAVE_FMAF",
                 _T + " o[t] = __builtin_fmaf(i[t], i[t + 64u], i[t + 128u]);", "float",
                 expect=(r"v_fma(c|mk|ak)?_f32(_e32|_e64)?",)),
    BuiltinProbe("fminf", "__builtin_fminf", "VI_HAVE_FMINF",
                 _T + " o[t] = __builtin_fminf(i[t], i[t + 64u]);", "float",
                 expect=(r"v_min_f32(_e32|_e64)?",)),
    BuiltinProbe("fmaxf", "__builtin_fmaxf", "VI_HAVE_FMAXF",
                 _T + " o[t] = __builtin_fmaxf(i[t], i[t + 64u]);", "float",
                 expect=(r"v_max_f32(_e32|_e64)?",)),
    BuiltinProbe("floorf", "__builtin_floorf", "VI_HAVE_FLOORF",
                 _T + " o[t] = __builtin_floorf(i[t]);", "float",
                 expect=(r"v_floor_f32(_e32|_e64)?",)),
    BuiltinProbe("fabsf", "__builtin_fabsf", "VI_HAVE_FABSF",
                 _T + " o[t] = __builtin_fabsf(i[t]);", "float"),
    BuiltinProbe("copysignf", "__builtin_copysignf", "VI_HAVE_COPYSIGNF",
                 _T + " o[t] = __builtin_copysignf(i[t], i[t + 64u]);", "float"),
    BuiltinProbe("amdgcn_fence", "__builtin_amdgcn_fence", "VI_HAVE_AMDGCN_FENCE",
                 "local uint l[64]; " + _T + " l[t] = i[t]; "
                 "__builtin_amdgcn_fence(__ATOMIC_RELEASE, \"workgroup\"); "
                 "__builtin_amdgcn_fence(__ATOMIC_ACQUIRE, \"workgroup\"); o[t] = l[63u - t];"),
    BuiltinProbe("amdgcn_s_barrier", "__builtin_amdgcn_s_barrier", "VI_HAVE_AMDGCN_S_BARRIER",
                 "local uint l[256]; " + _T + " l[t] = i[t]; __builtin_amdgcn_s_barrier(); o[t] = l[255u - t];",
                 expect=(r"s_barrier",)),
    BuiltinProbe("atomic_fetch_add", "__atomic_fetch_add", "VI_HAVE_ATOMIC_FETCH_ADD",
                 _T + " (void)__atomic_fetch_add(&o[i[t] & 15u], 1u, __ATOMIC_RELAXED);",
                 expect=(r"global_atomic_add(_rtn)?",)),
    BuiltinProbe("readfirstlane", "__builtin_amdgcn_readfirstlane", "VI_HAVE_READFIRSTLANE",
                 _T + " o[t] = (uint)__builtin_amdgcn_readfirstlane((int)i[t]);",
                 expect=(r"v_readfirstlane_b32",)),
    BuiltinProbe("ballot_w32", "__builtin_amdgcn_ballot_w32", "VI_HAVE_BALLOT_W32",
                 _T + " o[t] = __builtin_amdgcn_ballot_w32(i[t] > 5u);",
                 expect=(r"v_cmp_.*",)),
    BuiltinProbe("ds_bpermute", "__builtin_amdgcn_ds_bpermute", "VI_HAVE_DS_BPERMUTE",
                 _T + " o[t] = (uint)__builtin_amdgcn_ds_bpermute((int)(((t + 1u) & 31u) << 2), (int)i[t]);",
                 expect=(r"ds_bpermute_b32",)),
    BuiltinProbe("f16", "cl_khr_fp16 (half)/(float) casts", "VI_HAVE_F16",
                 _T + " half h = (half)i[t]; o[t] = (float)h;", "float",
                 expect=(r"v_cvt_f16_f32(_e32|_e64)?", r"v_cvt_f32_f16(_e32|_e64)?"),
                 prelude="#pragma OPENCL EXTENSION cl_khr_fp16 : enable\n"),
    BuiltinProbe("pragma_fp_contract_off", "#pragma OPENCL FP_CONTRACT OFF", None,
                 _T + " o[t] = i[t] * i[t + 64u] + i[t + 128u];", "float",
                 expect=(r"v_mul_f32(_e32|_e64)?", r"v_add_f32(_e32|_e64)?"),
                 forbid=(r"v_fma.*", r"v_mac.*", r"v_mad_f32.*"),
                 prelude="#pragma OPENCL FP_CONTRACT OFF\n", fatal=True),
)

# shim wrapper -> probes it needs. build_corpus checks this table against vi_amdgcn.h both ways.
WRAPPERS: dict[str, tuple[str, ...]] = {
    "vi_local_id_x": ("workitem_id_x",),
    "vi_local_id_y": ("workitem_id_y",),
    "vi_group_id_x": ("workgroup_id_x",),
    "vi_group_id_y": ("workgroup_id_y",),
    "vi_global_id_x": ("workitem_id_x", "workgroup_id_x"),
    "vi_global_id_y": ("workitem_id_y", "workgroup_id_y"),
    "vi_fmaf": ("fmaf",),
    "vi_fminf": ("fminf",),
    "vi_fmaxf": ("fmaxf",),
    "vi_floorf": ("floorf",),
    "vi_fabsf": ("fabsf",),
    "vi_copysignf": ("copysignf",),
    "vi_barrier": ("amdgcn_fence", "amdgcn_s_barrier"),
    "vi_atomic_add_u32": ("atomic_fetch_add",),
    "vi_readfirstlane_u32": ("readfirstlane",),
    "vi_ballot": ("ballot_w32",),
    "vi_bpermute_u32": ("ds_bpermute",),
    "vi_f32_to_f16": ("f16",),
    "vi_f16_to_f32": ("f16",),
}

# OpenCL C library functions that have no definition under -nogpulib. A kernel that calls one is a
# source bug (fatal), not a drop: it must go through the shim.
_LIBCALL_RE = re.compile(
    r"\b(get_\w+|barrier|work_group_\w+|sub_group_\w+|mem_fence|read_mem_fence|write_mem_fence|"
    r"atomic_\w+|atom_\w+|fma|mad|mad24|mul24|mad_hi|mul_hi|mad_sat|add_sat|sub_sat|hadd|rhadd|"
    r"fmin|fmax|min|max|clamp|floor|ceil|round|trunc|rint|fabs|abs|abs_diff|copysign|popcount|clz|ctz|"
    r"rotate|select|bitselect|upsample|vload\w*|vstore\w*|convert_\w+|as_\w+|native_\w+|half_\w+|"
    r"sqrt|rsqrt|cbrt|exp\w*|log\w*|pow\w*|sin\w*|cos\w*|tan\w*|printf|prefetch|async_\w+|"
    r"wait_group_events|nan|isnan|isinf|isfinite|signbit|any|all|shuffle\w*|dot|cross|length|"
    r"distance|normalize)\s*\(")
# Compiler-reserved callables (__builtin_*, __atomic_*, __c11_atomic_*, __opencl_atomic_*, ...) are
# builtins too: a kernel that calls one directly bypasses the shim and its probe/drop accounting.
_RESERVED_CALL_RE = re.compile(r"(?<![A-Za-z0-9_])(__[A-Za-z0-9_]+)\s*\(")
_RESERVED_CALL_ALLOWED = {"__attribute__"}
_WRAPPER_USE_RE = re.compile(r"\b(vi_[A-Za-z0-9_]+)\s*\(")
_SHIM_DEF_RE = re.compile(r"static\s+inline\s+[A-Za-z_][A-Za-z0-9_ ]*?\b(vi_[A-Za-z0-9_]+)\s*\(")
_KERNEL_DEF_RE = re.compile(r"\bkernel\s+void\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(")

SCALAR_SIZES = {"u32": 4, "i32": 4, "f32": 4, "u64": 8, "i64": 8}
BUFFER_ELEMS = {"u32": 4, "i32": 4, "f32": 4, "u64": 8, "f16": 2}
GENERATORS = {"zero", "u32", "u32_below", "u64", "f32"}


class CorpusError(Exception):
    """Contract violation: the corpus cannot be produced or does not verify."""


class EnvError(Exception):
    """Usage or environment problem (no WSL, tool missing)."""


# =============================================================================== hashing / text
def norm_text(data: bytes) -> bytes:
    """Line-ending normalisation for text files: CRLF and lone CR become LF."""
    return data.replace(b"\r\n", b"\n").replace(b"\r", b"\n")


def sha256_file(path: Path, text: bool) -> str:
    data = path.read_bytes()
    return hashlib.sha256(norm_text(data) if text else data).hexdigest()


def decode(data: bytes) -> str:
    # wsl.exe reports its own errors in UTF-16LE; Linux tools write UTF-8.
    if data.count(b"\x00") > len(data) // 4:
        return data.decode("utf-16-le", errors="replace")
    return data.decode("utf-8", errors="replace")


# =============================================================================== ELF reader
@dataclass
class ElfSection:
    index: int
    name: str
    sh_type: int
    addr: int
    offset: int
    size: int
    link: int
    entsize: int


@dataclass
class ElfSymbol:
    index: int
    table: str
    name: str
    info: int
    shndx: int
    value: int
    size: int


@dataclass
class ElfInfo:
    ei_class: int
    ei_data: int
    osabi: int
    abiversion: int
    e_type: int
    e_machine: int
    e_flags: int
    sections: list[ElfSection] = field(default_factory=list)
    symbols: list[ElfSymbol] = field(default_factory=list)


def _cstr(blob: bytes, off: int) -> str:
    if off >= len(blob):
        raise CorpusError(f"string offset {off} outside string table ({len(blob)} bytes)")
    end = blob.find(b"\x00", off)
    return blob[off:(end if end >= 0 else len(blob))].decode("utf-8", errors="replace")


def parse_elf(data: bytes) -> ElfInfo:
    """Bounds-checked ELF64 little-endian header, section and symbol-table reader."""
    if len(data) < ELF64_EHDR_SIZE or data[:4] != ELF_MAGIC:
        raise CorpusError("not an ELF file")
    if data[EI_CLASS] != ELFCLASS64 or data[EI_DATA] != ELFDATA2LSB:
        raise CorpusError(f"not ELF64 little-endian (class {data[EI_CLASS]}, data {data[EI_DATA]})")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    e_shoff, = struct.unpack_from("<Q", data, 40)
    e_flags, = struct.unpack_from("<I", data, 48)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 58)
    info = ElfInfo(data[EI_CLASS], data[EI_DATA], data[EI_OSABI], data[EI_ABIVERSION], e_type, e_machine, e_flags)
    if e_shnum == 0:
        return info
    if e_shentsize != ELF64_SHDR.size or e_shoff + e_shnum * ELF64_SHDR.size > len(data):
        raise CorpusError("section header table outside the file")
    raw = []
    for idx in range(e_shnum):
        (sh_name, sh_type, _flags, sh_addr, sh_offset, sh_size, sh_link, _info, _align,
         sh_entsize) = ELF64_SHDR.unpack_from(data, e_shoff + idx * ELF64_SHDR.size)
        if sh_type != SHT_NOBITS and sh_offset + sh_size > len(data):
            raise CorpusError(f"section {idx} outside the file")
        raw.append((sh_name, sh_type, sh_addr, sh_offset, sh_size, sh_link, sh_entsize))
    if e_shstrndx >= e_shnum:
        raise CorpusError("e_shstrndx out of range")
    _, _, _, str_off, str_size, _, _ = raw[e_shstrndx]
    shstr = data[str_off:str_off + str_size]
    for idx, (nm, typ, addr, off, size, link, ent) in enumerate(raw):
        info.sections.append(ElfSection(idx, _cstr(shstr, nm) if shstr else "", typ, addr, off, size, link, ent))
    for sec in info.sections:
        if sec.sh_type not in (SHT_SYMTAB, SHT_DYNSYM):
            continue
        if sec.entsize != ELF64_SYM.size or sec.link >= len(info.sections):
            raise CorpusError(f"malformed symbol table {sec.name}")
        strsec = info.sections[sec.link]
        strtab = data[strsec.offset:strsec.offset + strsec.size]
        for k in range(sec.size // ELF64_SYM.size):
            st_name, st_info, _other, st_shndx, st_value, st_size = ELF64_SYM.unpack_from(
                data, sec.offset + k * ELF64_SYM.size)
            info.symbols.append(ElfSymbol(k, sec.name, _cstr(strtab, st_name) if st_name else "",
                                          st_info, st_shndx, st_value, st_size))
    return info


def undefined_symbols(info: ElfInfo) -> list[str]:
    """Every symbol-table entry except the mandatory null entry 0 that has st_shndx == SHN_UNDEF."""
    return sorted(f"{s.table}[{s.index}]:{s.name or '<noname>'}" for s in info.symbols
                  if s.index != 0 and s.shndx == SHN_UNDEF)


def symbol_bytes(data: bytes, info: ElfInfo, sym: ElfSymbol, size: int) -> bytes:
    if sym.shndx == SHN_UNDEF or sym.shndx >= SHN_LORESERVE or sym.shndx >= len(info.sections):
        raise CorpusError(f"symbol {sym.name} has no section")
    sec = info.sections[sym.shndx]
    # ET_REL: st_value is a section offset (sh_addr 0); ET_DYN: st_value is an address.
    off = sec.offset + (sym.value - sec.addr)
    if sym.value < sec.addr or off + size > sec.offset + sec.size:
        raise CorpusError(f"symbol {sym.name} outside its section")
    return data[off:off + size]


# =============================================================================== listing / notes
_INSN_RE = re.compile(r"^\s+([a-z][a-z0-9_]*)\b")
_LABEL_RE = re.compile(r"^[0-9a-fA-F]+ <([^>]+)>:\s*$")


def listing_blocks(text: str) -> dict[str, list[str]]:
    """llvm-objdump -d text -> {symbol: [mnemonic, ...]} (instruction lines only)."""
    blocks: dict[str, list[str]] = {}
    cur: list[str] | None = None
    for line in text.splitlines():
        m = _LABEL_RE.match(line)
        if m:
            cur = blocks.setdefault(m.group(1), [])
            continue
        if cur is not None:
            mi = _INSN_RE.match(line)
            if mi:
                cur.append(mi.group(1))
    return blocks


def _yaml_scalar(text: str) -> Any:
    if len(text) >= 2 and text[0] == text[-1] == "'":
        return text[1:-1].replace("''", "'")
    if len(text) >= 2 and text[0] == text[-1] == '"':
        return text[1:-1]
    if re.fullmatch(r"-?\d+", text):
        return int(text)
    if text in ("true", "false"):
        return text == "true"
    return text


def _is_map_line(text: str) -> bool:
    return not text.startswith(("'", '"')) and (": " in text or text.endswith(":"))


def parse_yaml_subset(lines: list[str]) -> Any:
    """Block-style YAML as printed by llvm-readobj for NT_AMDGPU_METADATA (maps, lists, scalars)."""
    toks = [[len(r) - len(r.lstrip(" ")), r.strip()] for r in lines if r.strip()]
    pos = 0

    def is_item(t: str) -> bool:
        return t == "-" or t.startswith("- ")

    def node(ind: int) -> Any:
        return seq(ind) if is_item(toks[pos][1]) else mapping(ind)

    def seq(ind: int) -> list[Any]:
        nonlocal pos
        out: list[Any] = []
        while pos < len(toks) and toks[pos][0] == ind and is_item(toks[pos][1]):
            rest = toks[pos][1][1:].lstrip()
            if not rest:
                pos += 1
                out.append(node(toks[pos][0]) if pos < len(toks) and toks[pos][0] > ind else None)
            elif _is_map_line(rest):
                toks[pos] = [ind + 2, rest]
                out.append(mapping(ind + 2))
            else:
                out.append(_yaml_scalar(rest))
                pos += 1
        return out

    def mapping(ind: int) -> dict[str, Any]:
        nonlocal pos
        out: dict[str, Any] = {}
        while pos < len(toks) and toks[pos][0] == ind and not is_item(toks[pos][1]):
            text = toks[pos][1]
            if not _is_map_line(text):
                raise CorpusError(f"metadata: unexpected line {text!r}")
            key, _, rest = text.partition(":")
            rest = rest.strip()
            pos += 1
            if rest:
                out[key] = _yaml_scalar(rest)
            elif pos < len(toks) and (toks[pos][0] > ind or (toks[pos][0] == ind and is_item(toks[pos][1]))):
                out[key] = node(toks[pos][0])
            else:
                out[key] = None
        return out

    if not toks:
        raise CorpusError("metadata: empty document")
    result = node(toks[0][0])
    if pos != len(toks):
        raise CorpusError(f"metadata: trailing content at {toks[pos][1]!r}")
    return result


def metadata_from_notes(text: str) -> dict[str, Any]:
    """Extract the NT_AMDGPU_METADATA document that llvm-readobj --notes prints."""
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.strip().startswith("AMDGPU Metadata:") and line.rstrip().endswith("---"):
            body: list[str] = []
            for nxt in lines[i + 1:]:
                if nxt.strip() == "...":
                    meta = parse_yaml_subset(body)
                    if not isinstance(meta, dict):
                        raise CorpusError("metadata: not a mapping")
                    return meta
                body.append(nxt)
            raise CorpusError("metadata: no '...' terminator")
    raise CorpusError("no 'AMDGPU Metadata' note in llvm-readobj output")


# =============================================================================== spec / sources
def strip_c_comments(src: str) -> str:
    src = re.sub(r"/\*.*?\*/", " ", src, flags=re.S)
    return re.sub(r"//[^\n]*", " ", src)


def shim_wrappers(shim_text: str) -> set[str]:
    return set(_SHIM_DEF_RE.findall(strip_c_comments(shim_text)))


def kernel_wrappers(cl_text: str) -> set[str]:
    return set(_WRAPPER_USE_RE.findall(strip_c_comments(cl_text)))


def lint_kernel(name: str, cl_text: str) -> list[str]:
    """Source rules: one kernel named like the file, no direct builtins, no OpenCL library calls,
    and only wrappers the shim defines."""
    code = strip_c_comments(cl_text)
    problems = []
    kernels = _KERNEL_DEF_RE.findall(code)
    if kernels != [name]:
        problems.append(f"{name}.cl must define exactly one kernel named {name} (found {kernels})")
    if "__builtin_" in code:
        problems.append(f"{name}.cl calls a __builtin_ directly; kernels call only the vi_amdgcn.h shim")
    reserved = sorted({m.group(1) for m in _RESERVED_CALL_RE.finditer(code)} - _RESERVED_CALL_ALLOWED)
    reserved = [r for r in reserved if not r.startswith("__builtin_")]  # reported above
    if reserved:
        problems.append(f"{name}.cl calls compiler builtins {reserved} directly; kernels call only the vi_amdgcn.h shim")
    if "#include" in code:
        problems.append(f"{name}.cl has an #include; the shim is injected with -include")
    libcalls = sorted(set(m.group(1) for m in _LIBCALL_RE.finditer(code)))
    if libcalls:
        problems.append(f"{name}.cl calls OpenCL library functions {libcalls} (undefined under -nogpulib)")
    unknown = sorted(w for w in kernel_wrappers(cl_text) if w not in WRAPPERS)
    if unknown:
        problems.append(f"{name}.cl uses unknown shim functions {unknown}")
    return problems


def kernel_probes(cl_text: str) -> list[str]:
    """The builtin probes a kernel depends on, through the shim wrappers it calls."""
    return sorted({p for w in kernel_wrappers(cl_text) for p in WRAPPERS[w]})


def plan_kernels(sources: dict[str, Path], ok_probes: set[str],
                 builtin_records: list[dict[str, Any]]) -> tuple[list[str], list[dict[str, Any]]]:
    """Split the kernels into survivors and drops. A kernel is dropped when any probe behind a shim
    wrapper it calls failed; every failed probe is recorded as a reason. Nothing is dropped silently."""
    reasons = {r["id"]: r["reason"] for r in builtin_records}
    survivors: list[str] = []
    drops: list[dict[str, Any]] = []
    for name in sorted(sources):
        failed = [p for p in kernel_probes(sources[name].read_text(encoding="utf-8")) if p not in ok_probes]
        if failed:
            drops.append({"name": name, "cl": f"kernels/{name}.cl",
                          "cl_sha256": sha256_file(sources[name], text=True),
                          "reasons": [f"probe {p} failed: {reasons.get(p, 'no probe record')}" for p in failed]})
        else:
            survivors.append(name)
    return survivors, drops


def load_spec(corpus: Path) -> dict[str, Any]:
    spec = json.loads((corpus / SPEC_NAME).read_text(encoding="utf-8"))
    if spec.get("schema") != SPEC_SCHEMA:
        raise CorpusError(f"{SPEC_NAME}: schema must be {SPEC_SCHEMA}")
    for name, k in spec["kernels"].items():
        where = f"{SPEC_NAME}:{name}"
        for key in ("workgroup_size", "grid", "ulp_budget", "args", "expect_mnemonics", "ref"):
            if key not in k:
                raise CorpusError(f"{where}: missing '{key}'")
        launches = [(k["workgroup_size"], k["grid"])] + [(a["workgroup_size"], a["grid"]) for a in k.get("alt_launches", [])]
        for wg, grid in launches:
            if len(wg) != 3 or len(grid) != 3 or min(wg + grid) < 1:
                raise CorpusError(f"{where}: workgroup_size/grid must be 3 positive integers")
        names = [a["name"] for a in k["args"]]
        if len(set(names)) != len(names):
            raise CorpusError(f"{where}: duplicate argument names")
        for a in k["args"]:
            kind = a.get("kind")
            if kind == "buffer":
                if a.get("elem") not in BUFFER_ELEMS or int(a.get("count", 0)) < 1:
                    raise CorpusError(f"{where}.{a['name']}: buffer needs elem {sorted(BUFFER_ELEMS)} and count >= 1")
                if a.get("init", {}).get("gen") not in GENERATORS:
                    raise CorpusError(f"{where}.{a['name']}: init.gen must be one of {sorted(GENERATORS)}")
            elif kind == "scalar":
                if a.get("type") not in SCALAR_SIZES:
                    raise CorpusError(f"{where}.{a['name']}: scalar type must be one of {sorted(SCALAR_SIZES)}")
                v = a.get("value")
                if not (isinstance(v, (int, float)) or v in ("wg.x", "wg.y", "wg.z")):
                    raise CorpusError(f"{where}.{a['name']}: scalar value must be a number or wg.x/wg.y/wg.z")
            elif kind == "struct":
                if int(a.get("size", 0)) < 1 or not a.get("fields"):
                    raise CorpusError(f"{where}.{a['name']}: struct needs size and fields")
            else:
                raise CorpusError(f"{where}.{a['name']}: kind must be buffer|scalar|struct")
        if not isinstance(k["ulp_budget"], int) or k["ulp_budget"] < 0:
            raise CorpusError(f"{where}: ulp_budget must be a non-negative integer")
        if k["ulp_budget"] and not any(a.get("elem") in ("f32", "f16") for a in k["args"] if a["kind"] == "buffer"):
            raise CorpusError(f"{where}: integer-only kernels must have ulp_budget 0")
    return spec


def corpus_sources(corpus: Path) -> dict[str, Path]:
    return {p.stem: p for p in sorted((corpus / "kernels").glob("*.cl"))}


# =============================================================================== WSL runner
class Wsl:
    # wsl.exe occasionally exits 0xFFFFFFFF with no output at all after ~30 s (observed twice on this
    # machine while the distribution instance was being stopped or started). Only that exact case is
    # retried: a Linux tool's own non-zero exit is an answer, even when silent (`which ld.lld-18`
    # exits 1 with no output when lld is absent, and must not cost 3 retries per build).
    RETRIES = 3
    LAUNCHER_FAILURE_RC = (0xFFFFFFFF, -1)

    @classmethod
    def is_launcher_failure(cls, p: subprocess.CompletedProcess[bytes]) -> bool:
        return p.returncode in cls.LAUNCHER_FAILURE_RC and not p.stdout and not p.stderr

    def __init__(self, exe: str, distro: str | None, timeout: int = 300) -> None:
        self.exe = exe
        self.distro = distro
        self.timeout = timeout
        self._keepalive: subprocess.Popen[bytes] | None = None

    def _cmd(self, argv: list[str], cwd: str | None) -> list[str]:
        cmd = [self.exe]
        if self.distro:
            cmd += ["-d", self.distro]
        if cwd:
            cmd += ["--cd", cwd]
        return cmd + ["-e", *argv]

    def run(self, argv: list[str], cwd: str | None = None) -> subprocess.CompletedProcess[bytes]:
        cmd = self._cmd(argv, cwd)
        try:
            for attempt in range(self.RETRIES + 1):
                p = subprocess.run(cmd, capture_output=True, timeout=self.timeout, check=False)
                if not self.is_launcher_failure(p) or attempt == self.RETRIES:
                    return p
                time.sleep(1.0 + 2.0 * attempt)
            return p  # pragma: no cover - loop always returns
        except FileNotFoundError as exc:
            raise EnvError(f"{self.exe} not found: WSL is required for --probe/--build") from exc
        except subprocess.TimeoutExpired as exc:
            raise EnvError(f"WSL command timed out after {self.timeout}s: {argv[0]}") from exc

    def start_keepalive(self, seconds: int = 1800) -> None:
        """Keep the distribution instance running for the whole build (no idle stop mid-run).
        Bounded by `sleep`, and stopped by stop_keepalive()."""
        try:
            self._keepalive = subprocess.Popen(self._cmd(["sleep", str(seconds)], None),
                                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except FileNotFoundError as exc:
            raise EnvError(f"{self.exe} not found: WSL is required for --probe/--build") from exc

    def stop_keepalive(self) -> None:
        if self._keepalive is not None:
            self._keepalive.terminate()
            try:
                self._keepalive.wait(timeout=30)
            except subprocess.TimeoutExpired:  # pragma: no cover - defensive
                self._keepalive.kill()
            self._keepalive = None

    def which(self, tool: str) -> bool:
        return self.run(["which", tool]).returncode == 0

    def wslpath(self, win: Path) -> str:
        p = self.run(["wslpath", "-a", str(win).replace("\\", "/")])
        out = decode(p.stdout).strip()
        if p.returncode != 0 or not out.startswith("/"):
            raise EnvError(f"wslpath failed for the staging directory: {decode(p.stderr).strip()}")
        return out

    def first_line(self, argv: list[str], contains: str = "") -> str:
        p = self.run(argv)
        if p.returncode != 0:
            raise EnvError(f"`{' '.join(argv)}` failed (rc {p.returncode}): {decode(p.stderr).strip()}")
        for line in decode(p.stdout).splitlines():
            if line.strip() and contains in line:
                return line.strip()
        raise EnvError(f"`{' '.join(argv)}` printed no line containing {contains!r}")


@dataclass
class Staging:
    win: Path
    linux: str


class Redactor:
    """Every string that might carry a local path goes through here before it is recorded."""

    def __init__(self) -> None:
        self.needles: list[str] = []
        home = str(Path.home())
        for h in (home, home.replace("\\", "/")):
            self.add(h)

    def add(self, s: str) -> None:
        if s and s not in self.needles:
            self.needles.append(s)
            self.needles.sort(key=len, reverse=True)

    def __call__(self, text: str) -> str:
        for n in self.needles:
            text = re.sub(re.escape(n), "<local>", text, flags=re.I)
        return text

    def leaks(self, text: str) -> list[str]:
        found = [n for n in self.needles if n.lower() in text.lower()]
        for pat in (r"/mnt/[a-z]/users/", r"[a-z]:[\\/]+users[\\/]+", r"/home/[^/\s]+/"):
            found += re.findall(pat, text, flags=re.I)
        return found


# =============================================================================== compile helpers
def probe_source(p: BuiltinProbe) -> str:
    return (f"{p.prelude}kernel void vi_probe(global {p.elem}* o, global const {p.elem}* i)\n"
            f"{{\n    {p.body}\n}}\n")


FLAG_PROBE_SOURCE = ("kernel void vi_probe(global uint* o)\n"
                     "{\n    o[__builtin_amdgcn_workitem_id_x()] = 7u;\n}\n")


@dataclass
class JobResult:
    rc: int
    out: bytes
    err: bytes


def run_batch(wsl: Wsl, st: Staging, label: str,
              jobs: list[tuple[str, list[str], str | None]]) -> dict[str, JobResult]:
    """Run many WSL commands with ONE wsl.exe launch: a generated POSIX sh script in the staging
    directory runs each job (stdout/stderr/exit code to jobs/<id>.*). A job with a `requires` file
    runs only if that file exists. Returns the results of the jobs that ran."""
    lines = ["#!/bin/sh", "# generated by tools/gpu_corpus/build_corpus.py; relative names only",
             "mkdir -p jobs",
             'run() { j="$1"; shift; "$@" > "jobs/$j.out" 2> "jobs/$j.err"; echo "$?" > "jobs/$j.rc"; }']
    for jid, argv, requires in jobs:
        cmd = "run " + " ".join(shlex.quote(a) for a in [jid, *argv])
        lines.append(f"if [ -f {shlex.quote(requires)} ]; then {cmd}; fi" if requires else cmd)
    lines.append("exit 0")
    script = f"{label}.sh"
    (st.win / script).write_bytes(("\n".join(lines) + "\n").encode("utf-8"))
    p = wsl.run(["sh", script], cwd=st.linux)
    if p.returncode != 0:
        raise EnvError(f"batch {label} failed to run in WSL (rc {p.returncode}): {decode(p.stderr).strip()[:400]}")
    results: dict[str, JobResult] = {}
    for jid, _, _ in jobs:
        rcf = st.win / "jobs" / f"{jid}.rc"
        if rcf.is_file():
            results[jid] = JobResult(int(rcf.read_text(encoding="ascii").strip()),
                                     (st.win / "jobs" / f"{jid}.out").read_bytes(),
                                     (st.win / "jobs" / f"{jid}.err").read_bytes())
    return results


@dataclass
class CompileResult:
    ok: bool
    reason: str
    obj: bytes = b""
    listing: str = ""
    mnemonics: list[str] = field(default_factory=list)


def compile_many(wsl: Wsl, st: Staging, red: Redactor, label: str,
                 items: list[tuple[str, str, list[str]]]) -> dict[str, CompileResult]:
    """items: (stem, source, flags). Compile + disassemble each in one batch, then apply the hard
    rules: clean compile, valid ELF, zero undefined symbols, no forbidden instruction, s_endpgm."""
    jobs: list[tuple[str, list[str], str | None]] = []
    for stem, source, flags in items:
        (st.win / f"{stem}.cl").write_bytes(source.encode("utf-8"))
        jobs.append((f"c_{stem}", [CLANG, *flags, "-c", f"{stem}.cl", "-o", f"{stem}.o"], None))
        jobs.append((f"d_{stem}", [OBJDUMP, "-d", f"--mcpu={MCPU}", f"{stem}.o"], f"{stem}.o"))
    res = run_batch(wsl, st, label, jobs)
    out: dict[str, CompileResult] = {}
    for stem, _, _ in items:
        c = res.get(f"c_{stem}")
        if c is None or c.rc != 0:
            err = decode(c.err) if c else "did not run"
            first = next((ln for ln in err.splitlines() if "error" in ln), err.strip())
            out[stem] = CompileResult(False, red(f"compile failed (rc {c.rc if c else '-'}): {first.strip()}"))
            continue
        d = res.get(f"d_{stem}")
        if d is None or d.rc != 0:
            out[stem] = CompileResult(False, red(f"llvm-objdump failed: {decode(d.err).strip() if d else 'did not run'}"))
            continue
        obj = (st.win / f"{stem}.o").read_bytes()
        listing = decode(d.out)
        mn = [m for block in listing_blocks(listing).values() for m in block]
        try:
            info = parse_elf(obj)
        except CorpusError as exc:
            out[stem] = CompileResult(False, f"bad ELF: {exc}")
            continue
        und = undefined_symbols(info)
        bad = sorted(set(mn) & set(FORBIDDEN_MNEMONICS))
        if und:
            out[stem] = CompileResult(False, f"undefined symbols {und}", obj, listing, mn)
        elif bad:
            out[stem] = CompileResult(False, f"forbidden instructions {bad}", obj, listing, mn)
        elif "s_endpgm" not in mn:
            out[stem] = CompileResult(False, "no s_endpgm", obj, listing, mn)
        else:
            out[stem] = CompileResult(True, "ok", obj, listing, mn)
    return out


def missing_expectations(mnemonics: list[str], expect: list[str] | tuple[str, ...]) -> list[str]:
    uniq = set(mnemonics)
    return [rx for rx in expect if not any(re.fullmatch(rx, m) for m in uniq)]


def forbidden_hits(mnemonics: list[str], forbid: list[str] | tuple[str, ...]) -> list[str]:
    uniq = set(mnemonics)
    return sorted({m for m in uniq for rx in forbid if re.fullmatch(rx, m)})


# =============================================================================== probe
@dataclass
class ProbeOutcome:
    flags_accepted: list[str]
    flags_dropped: list[dict[str, str]]
    flag_records: list[dict[str, Any]]
    builtin_records: list[dict[str, Any]]
    ok_probes: set[str]
    defines: list[str]


def _flag_stem(flag: str) -> str:
    return "probe_flag_" + re.sub(r"[^a-z0-9]+", "_", flag.lower()).strip("_")


def run_probes(wsl: Wsl, st: Staging, red: Redactor) -> ProbeOutcome:
    # batch 1: the verified base command, then base + each extra flag on its own
    items = [("probe_base", FLAG_PROBE_SOURCE, BASE_FLAGS)]
    items += [(_flag_stem(fp.flag), FLAG_PROBE_SOURCE, BASE_FLAGS + [fp.flag]) for fp in FLAG_PROBES]
    res = compile_many(wsl, st, red, "probe_flags", items)
    base = res["probe_base"]
    flag_records: list[dict[str, Any]] = [{"flag": "(base command)", "required": True, "ok": base.ok,
                                           "reason": base.reason}]
    if not base.ok:
        raise CorpusError(f"the verified base command no longer works: {base.reason}")
    accepted: list[str] = []
    dropped: list[dict[str, str]] = []
    for fp in FLAG_PROBES:
        r = res[_flag_stem(fp.flag)]
        rec: dict[str, Any] = {"flag": fp.flag, "required": fp.required, "ok": r.ok, "reason": r.reason, "why": fp.why}
        if r.ok and fp.flag == "-mcode-object-version=5":
            info = parse_elf(r.obj)
            rec["evidence"] = {"EI_OSABI": info.osabi, "EI_ABIVERSION": info.abiversion}
            if info.osabi != ELFOSABI_AMDGPU_HSA or info.abiversion != ELFABIVERSION_AMDGPU_HSA_V5:
                rec["ok"] = False
                rec["reason"] = (f"accepted but EI_OSABI/EI_ABIVERSION = {info.osabi}/{info.abiversion}, "
                                 f"want {ELFOSABI_AMDGPU_HSA}/{ELFABIVERSION_AMDGPU_HSA_V5} (code object v5)")
        flag_records.append(rec)
        if rec["ok"]:
            accepted.append(fp.flag)
        elif fp.required:
            raise CorpusError(f"required flag {fp.flag} failed its probe: {rec['reason']}")
        else:
            dropped.append({"flag": fp.flag, "reason": rec["reason"]})
    # batch 2: one tiny kernel per candidate builtin, with the accepted flags
    flags = BASE_FLAGS + accepted
    res = compile_many(wsl, st, red, "probe_builtins",
                       [(f"probe_{bp.pid}", probe_source(bp), flags) for bp in BUILTIN_PROBES])
    records: list[dict[str, Any]] = []
    ok_probes: set[str] = set()
    for bp in BUILTIN_PROBES:
        r = res[f"probe_{bp.pid}"]
        ok, reason = r.ok, r.reason
        if ok:
            miss = missing_expectations(r.mnemonics, bp.expect)
            hits = forbidden_hits(r.mnemonics, bp.forbid)
            if miss:
                ok, reason = False, f"compiled, but no instruction matches {miss}"
            elif hits:
                ok, reason = False, f"compiled, but found forbidden {hits}"
        evidence = sorted({m for m in set(r.mnemonics) for rx in bp.expect if re.fullmatch(rx, m)})
        records.append({"id": bp.pid, "builtin": bp.builtin, "macro": bp.macro, "ok": ok, "reason": reason,
                        "expect": list(bp.expect), "evidence": evidence})
        if ok:
            ok_probes.add(bp.pid)
        elif bp.fatal:
            raise CorpusError(f"probe {bp.pid} ({bp.builtin}) failed and the references depend on it: {reason}")
    defines = sorted(f"-D{bp.macro}=1" for bp in BUILTIN_PROBES if bp.macro and bp.pid in ok_probes)
    return ProbeOutcome(accepted, dropped, flag_records, records, ok_probes, defines)


# =============================================================================== build
@dataclass
class KernelOutput:
    name: str
    obj_name: str
    obj: bytes
    listing: str
    notes: str


def compile_kernel_pass(wsl: Wsl, st: Staging, red: Redactor, label: str, names: list[str],
                        flags: list[str], link: bool) -> dict[str, KernelOutput]:
    """Compile (and link, when ld.lld-18 exists), disassemble and dump notes for every kernel, in
    one WSL batch. Any failure is fatal: a kernel that passed its probes must build."""
    jobs: list[tuple[str, list[str], str | None]] = []
    objs: dict[str, str] = {}
    for k in names:
        jobs.append((f"c_{k}", [CLANG, *flags, "-include", SHIM_NAME, "-c", f"kernels/{k}.cl", "-o", f"{k}.o"], None))
        objs[k] = f"{k}.o"
        if link:
            # Only taken when ld.lld-18 exists in WSL (OA-8). Not exercised on the owner's machine yet.
            jobs.append((f"l_{k}", [LLD, "-shared", "--no-undefined", "-o", f"{k}.hsaco", f"{k}.o"], f"{k}.o"))
            objs[k] = f"{k}.hsaco"
        jobs.append((f"d_{k}", [OBJDUMP, "-d", f"--mcpu={MCPU}", objs[k]], objs[k]))
        jobs.append((f"n_{k}", [READOBJ, "--notes", "--symbols", "--sections", objs[k]], objs[k]))
    res = run_batch(wsl, st, label, jobs)
    out: dict[str, KernelOutput] = {}
    for k in names:
        for step in ("c", "l", "d", "n") if link else ("c", "d", "n"):
            r = res.get(f"{step}_{k}")
            if r is None or r.rc != 0:
                detail = decode(r.err).strip() if r else "did not run"
                raise CorpusError(red(f"{k}: step {step} failed (rc {r.rc if r else '-'}):\n{detail}"))
        out[k] = KernelOutput(k, objs[k], (st.win / objs[k]).read_bytes(),
                              norm_text(res[f"d_{k}"].out).decode("utf-8"),
                              norm_text(res[f"n_{k}"].out).decode("utf-8"))
    return out


def make_staging(root: Path, wsl: Wsl, red: Redactor, label: str, corpus: Path, kernels: list[str]) -> Staging:
    win = root / label
    (win / "kernels").mkdir(parents=True)
    (win / SHIM_NAME).write_bytes(norm_text((corpus / SHIM_NAME).read_bytes()))
    for k in kernels:
        (win / "kernels" / f"{k}.cl").write_bytes(norm_text((corpus / "kernels" / f"{k}.cl").read_bytes()))
    linux = wsl.wslpath(win)
    red.add(str(win))
    red.add(str(win).replace("\\", "/"))
    red.add(linux)
    return Staging(win, linux)


def _arg_size(a: dict[str, Any]) -> int:
    if a["kind"] == "buffer":
        return 8
    if a["kind"] == "scalar":
        return SCALAR_SIZES[a["type"]]
    return int(a["size"])


def validate_kernel(spec_k: dict[str, Any], out: KernelOutput, expect_etype: int) -> dict[str, Any]:
    """Every structural rule on one kernel's outputs. Returns the per-kernel manifest facts."""
    name = out.name
    info = parse_elf(out.obj)
    errs: list[str] = []
    if info.e_machine != EM_AMDGPU:
        errs.append(f"e_machine {info.e_machine} != EM_AMDGPU {EM_AMDGPU}")
    if info.osabi != ELFOSABI_AMDGPU_HSA or info.abiversion != ELFABIVERSION_AMDGPU_HSA_V5:
        errs.append(f"EI_OSABI/EI_ABIVERSION {info.osabi}/{info.abiversion} is not AMDGPU_HSA code object v5")
    if info.e_flags & EF_AMDGPU_MACH != EF_AMDGPU_MACH_AMDGCN_GFX1030:
        errs.append(f"e_flags mach 0x{info.e_flags & EF_AMDGPU_MACH:x} != gfx1030 0x{EF_AMDGPU_MACH_AMDGCN_GFX1030:x}")
    if info.e_type != expect_etype:
        errs.append(f"e_type {info.e_type} != {expect_etype}")
    und = undefined_symbols(info)
    if und:
        errs.append(f"undefined symbols {und}")
    syms = {s.name: s for s in info.symbols if s.index != 0}
    fn, kd = syms.get(name), syms.get(f"{name}.kd")
    if fn is None or (fn.info & 0xF) != STT_FUNC:
        errs.append(f"no function symbol {name}")
    if kd is None or kd.size != KD_SIZE:
        errs.append(f"no {KD_SIZE}-byte kernel descriptor symbol {name}.kd")
        raise CorpusError(f"{name}: " + "; ".join(errs))
    kdb = symbol_bytes(out.obj, info, kd, KD_SIZE)
    props, = struct.unpack_from("<H", kdb, KD_KERNEL_CODE_PROPERTIES)
    kd_group, = struct.unpack_from("<I", kdb, KD_GROUP_SEGMENT_FIXED_SIZE)
    kd_private, = struct.unpack_from("<I", kdb, KD_PRIVATE_SEGMENT_FIXED_SIZE)
    kd_kernarg, = struct.unpack_from("<I", kdb, KD_KERNARG_SIZE)
    wave32_bit = (props >> KCP_ENABLE_WAVEFRONT_SIZE32_BIT) & 1
    if wave32_bit != 1:
        errs.append("kernel descriptor ENABLE_WAVEFRONT_SIZE32 is 0 (not wave32)")

    blocks = listing_blocks(out.listing)
    mn_all = [m for b in blocks.values() for m in b]
    if "s_endpgm" not in blocks.get(name, []):
        errs.append(f"no s_endpgm in the {name} block of the listing")
    bad = sorted(set(mn_all) & set(FORBIDDEN_MNEMONICS))
    if bad:
        errs.append(f"forbidden instructions {bad}")
    miss = missing_expectations(mn_all, spec_k["expect_mnemonics"])
    if miss:
        errs.append(f"expect_mnemonics not found: {miss}")
    hits = forbidden_hits(mn_all, spec_k.get("forbid_mnemonics", []))
    if hits:
        errs.append(f"forbid_mnemonics present: {hits}")

    meta = metadata_from_notes(out.notes)
    if meta.get("amdhsa.version") != [1, 2]:
        errs.append(f"amdhsa.version {meta.get('amdhsa.version')} != [1, 2] (code object v5)")
    kernels = meta.get("amdhsa.kernels") or []
    if len(kernels) != 1 or kernels[0].get(".name") != name:
        raise CorpusError(f"{name}: metadata must describe exactly this kernel ({[k.get('.name') for k in kernels]})")
    mk = kernels[0]
    if mk.get(".symbol") != f"{name}.kd":
        errs.append(f"metadata .symbol {mk.get('.symbol')} != {name}.kd")
    if mk.get(".wavefront_size") != 32:
        errs.append(f"metadata .wavefront_size {mk.get('.wavefront_size')} != 32")
    if mk.get(".uses_dynamic_stack") is not False:
        errs.append("metadata .uses_dynamic_stack is not false")
    if mk.get(".kernarg_segment_size") != kd_kernarg or mk.get(".group_segment_fixed_size") != kd_group \
            or mk.get(".private_segment_fixed_size") != kd_private:
        errs.append("metadata segment sizes disagree with the kernel descriptor")
    margs = mk.get(".args") or []
    explicit = [a for a in margs if not str(a.get(".value_kind", "")).startswith("hidden_")]
    hidden = [a for a in margs if str(a.get(".value_kind", "")).startswith("hidden_")]
    if len(explicit) != len(spec_k["args"]):
        errs.append(f"metadata has {len(explicit)} explicit args, spec has {len(spec_k['args'])}")
    args_out = []
    for idx, (sa, ma) in enumerate(zip(spec_k["args"], explicit)):
        vk = ma.get(".value_kind")
        want_vk = "global_buffer" if sa["kind"] == "buffer" else "by_value"
        if vk != want_vk:
            errs.append(f"arg {sa['name']}: value_kind {vk} != {want_vk}")
        if sa["kind"] == "buffer" and ma.get(".address_space") != "global":
            errs.append(f"arg {sa['name']}: address_space {ma.get('.address_space')} != global")
        if ma.get(".size") != _arg_size(sa):
            errs.append(f"arg {sa['name']}: size {ma.get('.size')} != {_arg_size(sa)}")
        rec = {"index": idx, "name": sa["name"], "kind": sa["kind"], "size": ma.get(".size"),
               "offset": ma.get(".offset"), "value_kind": vk}
        for key in ("elem", "count", "access", "init", "type", "value", "fields"):
            if key in sa:
                rec[key] = sa[key]
        if sa["kind"] == "buffer":
            rec["bytes"] = int(sa["count"]) * BUFFER_ELEMS[sa["elem"]]
        args_out.append(rec)
    if errs:
        raise CorpusError(f"{name}: " + "; ".join(errs))
    return {
        "kd": {"kernel_code_properties": props, "enable_wavefront_size32": wave32_bit,
               "group_segment_fixed_size": kd_group, "private_segment_fixed_size": kd_private,
               "kernarg_size": kd_kernarg},
        "metadata": {"wavefront_size": mk.get(".wavefront_size"), "sgpr_count": mk.get(".sgpr_count"),
                     "vgpr_count": mk.get(".vgpr_count"), "max_flat_workgroup_size": mk.get(".max_flat_workgroup_size"),
                     "kernarg_segment_size": mk.get(".kernarg_segment_size"),
                     "kernarg_segment_align": mk.get(".kernarg_segment_align"),
                     "group_segment_fixed_size": mk.get(".group_segment_fixed_size"),
                     "private_segment_fixed_size": mk.get(".private_segment_fixed_size")},
        "args": args_out,
        "hidden_args": [{"value_kind": a.get(".value_kind"), "offset": a.get(".offset"), "size": a.get(".size")}
                        for a in hidden],
        "mnemonic_count": len(mn_all),
    }


def build(corpus: Path, wsl: Wsl, probe_only: bool) -> int:
    red = Redactor()
    spec = load_spec(corpus)
    sources = corpus_sources(corpus)
    shim_text = (corpus / SHIM_NAME).read_text(encoding="utf-8")
    problems = []
    defined = shim_wrappers(shim_text)
    if defined != set(WRAPPERS):
        problems.append(f"shim wrappers {sorted(defined)} != build_corpus WRAPPERS {sorted(WRAPPERS)}")
    if set(spec["kernels"]) != set(sources):
        problems.append(f"{SPEC_NAME} kernels {sorted(spec['kernels'])} != kernels/*.cl {sorted(sources)}")
    for name, path in sources.items():
        problems += lint_kernel(name, path.read_text(encoding="utf-8"))
    if problems:
        raise CorpusError("source rules violated:\n  " + "\n  ".join(problems))

    for tool in (CLANG, OBJDUMP, READOBJ):
        if not wsl.which(tool):
            raise EnvError(f"{tool} not found in WSL (STATE.md 'Track B2' toolchain); nothing is installed by this tool")
    has_lld = wsl.which(LLD)
    toolchain = {
        "wsl_distro": wsl.first_line(["cat", "/etc/os-release"], "PRETTY_NAME=").split("=", 1)[1].strip('"'),
        "clang": wsl.first_line([CLANG, "--version"], "clang version"),
        "llvm_objdump": wsl.first_line([OBJDUMP, "--version"], "LLVM version"),
        "llvm_readobj": wsl.first_line([READOBJ, "--version"], "LLVM version"),
        "ld_lld": wsl.first_line([LLD, "--version"]) if has_lld else None,
    }

    tmp_root = Path(tempfile.mkdtemp(prefix="vi_gpu_corpus_"))
    try:
        st_probe = make_staging(tmp_root, wsl, red, "probe", corpus, [])
        po = run_probes(wsl, st_probe, red)
        print(f"flags accepted: {po.flags_accepted}; dropped: {po.flags_dropped}")
        for rec in po.flag_records:
            print(f"  flag  {rec['flag']:<28} {'ok' if rec['ok'] else 'FAIL'}  {rec['reason']}")
        for rec in po.builtin_records:
            print(f"  probe {rec['id']:<24} {'ok' if rec['ok'] else 'FAIL'}  {rec['reason']}  {rec['evidence']}")
        survivors, drops = plan_kernels(sources, po.ok_probes, po.builtin_records)
        for d in drops:
            print(f"  DROP  {d['name']}: {'; '.join(d['reasons'])}")
        if probe_only:
            print(f"probe: {len(survivors)} kernel(s) would survive, {len(drops)} dropped")
        # Checked before anything is compiled or written: a failed build never replaces out/.
        if len(survivors) < MIN_KERNELS:
            raise CorpusError(f"only {len(survivors)} kernel(s) survive the probes (< {MIN_KERNELS}): the corpus "
                              "would be too thin; out/ is left unchanged")
        if probe_only:
            return 0

        flags = BASE_FLAGS + po.flags_accepted + po.defines
        passes: list[dict[str, KernelOutput]] = []
        for label in ("pass1", "pass2"):
            st = make_staging(tmp_root, wsl, red, label, corpus, survivors)
            passes.append(compile_kernel_pass(wsl, st, red, label, survivors, flags, has_lld))
        differ = [k for k in survivors if (passes[0][k].obj, passes[0][k].listing, passes[0][k].notes)
                  != (passes[1][k].obj, passes[1][k].listing, passes[1][k].notes)]
        if differ:
            raise CorpusError(f"non-deterministic outputs between two identical compiles: {differ}")
        print(f"determinism: {len(survivors)} kernel(s) byte-identical across 2 passes")

        etype = ET_DYN if has_lld else ET_REL
        kernels_out = []
        for k in survivors:
            o = passes[0][k]
            sk = spec["kernels"][k]
            facts = validate_kernel(sk, o, etype)
            needed = kernel_probes(sources[k].read_text(encoding="utf-8"))
            entry: dict[str, Any] = {
                "name": k,
                "summary": sk.get("summary", ""),
                "cl": {"path": f"kernels/{k}.cl", "sha256": sha256_file(sources[k], text=True)},
                "object": {"path": f"{OUT_DIRNAME}/{o.obj_name}", "sha256": hashlib.sha256(o.obj).hexdigest(),
                           "bytes": len(o.obj)},
                "disasm": {"path": f"{OUT_DIRNAME}/{k}.s", "sha256": hashlib.sha256(o.listing.encode()).hexdigest()},
                "notes": {"path": f"{OUT_DIRNAME}/{k}.notes.txt", "sha256": hashlib.sha256(o.notes.encode()).hexdigest()},
                "e_type": ET_NAMES[etype],
                "e_type_value": etype,
                "kd_symbol": f"{k}.kd",
                "wave32": {"kd_enable_wavefront_size32": facts["kd"]["enable_wavefront_size32"],
                           "metadata_wavefront_size": facts["metadata"]["wavefront_size"]},
                "kernel_descriptor": facts["kd"],
                "metadata": facts["metadata"],
                "args": facts["args"],
                "hidden_args": facts["hidden_args"],
                "workgroup_size": sk["workgroup_size"],
                "grid": sk["grid"],
                "seeds": [1, 2, 3],
                "ref": sk["ref"],
                "ulp_budget": sk["ulp_budget"],
                "builtins_used": needed,
                "expect_mnemonics": sk["expect_mnemonics"],
            }
            for opt in ("alt_launches", "launch_constraints", "ulp_note", "forbid_mnemonics"):
                if opt in sk:
                    entry[opt] = sk[opt]
            entry["dropped"] = []
            kernels_out.append(entry)

        wave32_evidence = ("-mno-wavefrontsize64 accepted; every kernel descriptor also has ENABLE_WAVEFRONT_SIZE32 "
                           "(kernel_code_properties bit 10) and metadata .wavefront_size 32"
                           if "-mno-wavefrontsize64" in po.flags_accepted else
                           "-mno-wavefrontsize64 was rejected and dropped; wave32 evidence is the kernel descriptor's "
                           "ENABLE_WAVEFRONT_SIZE32 bit (kernel_code_properties bit 10, AMDHSAKernelDescriptor.h:224) "
                           "plus metadata .wavefront_size 32")
        manifest: dict[str, Any] = {
            "schema": MANIFEST_SCHEMA,
            "tool": {"path": "tools/gpu_corpus/build_corpus.py", "version": TOOL_VERSION},
            "paths_relative_to": "tests/gpu_corpus",
            "hash_policy": {"binary": "sha256 of the raw bytes (*.o, *.hsaco)",
                            "text": "sha256 of the bytes after CRLF/CR -> LF (*.cl, *.h, *.json, *.s, *.txt)"},
            "target": {"triple": TRIPLE, "mcpu": MCPU, "wave_size": 32, "code_object_version": 5,
                       "e_machine": EM_AMDGPU, "ei_osabi": ELFOSABI_AMDGPU_HSA,
                       "ei_abiversion": ELFABIVERSION_AMDGPU_HSA_V5,
                       "e_flags_mach": EF_AMDGPU_MACH_AMDGCN_GFX1030},
            "toolchain": toolchain,
            "flags": {"base": BASE_FLAGS, "extra_accepted": po.flags_accepted, "extra_dropped": po.flags_dropped,
                      "defines": po.defines, "include": SHIM_NAME},
            "commands": {
                "compile": " ".join([CLANG, *flags, "-include", SHIM_NAME, "-c", "kernels/<k>.cl", "-o", "<k>.o"]),
                "link": (f"{LLD} -shared --no-undefined -o <k>.hsaco <k>.o" if has_lld else None),
                "disasm": f"{OBJDUMP} -d --mcpu={MCPU} <obj> > out/<k>.s",
                "notes": f"{READOBJ} --notes --symbols --sections <obj> > out/<k>.notes.txt",
                "cwd": "a fresh staging directory holding kernels/ and the shim (relative names only)",
            },
            "link": {"linker": LLD, "available": has_lld, "e_type": ET_NAMES[etype],
                     "note": ("linked to ET_DYN code objects" if has_lld else
                              "ld.lld-18 absent in WSL (OA-8): objects stay ET_REL; the kernel descriptor's "
                              "entry offset is resolved by .rela.rodata")},
            "wave32_evidence": wave32_evidence,
            "probes": {"flags": po.flag_records, "builtins": po.builtin_records},
            "inputs": {
                "shim": {"path": SHIM_NAME, "sha256": sha256_file(corpus / SHIM_NAME, text=True)},
                "spec": {"path": SPEC_NAME, "sha256": sha256_file(corpus / SPEC_NAME, text=True)},
            },
            "conventions": spec.get("conventions", {}),
            "generators": spec.get("generators", {}),
            "forbidden_mnemonics": list(FORBIDDEN_MNEMONICS),
            "determinism": {"passes": 2, "identical": True},
            "kernels": kernels_out,
            "dropped": drops,
        }
        text_out = json.dumps(manifest, indent=2, ensure_ascii=True) + "\n"
        leaks = red.leaks(text_out)
        for k in survivors:
            leaks += red.leaks(passes[0][k].listing) + red.leaks(passes[0][k].notes)
            leaks += [n for n in red.needles if n.encode() in passes[0][k].obj]
        if leaks:
            raise CorpusError(f"refusing to write: local paths would leak into the corpus ({sorted(set(leaks))[:3]})")

        out_dir = corpus / OUT_DIRNAME
        out_dir.mkdir(exist_ok=True)
        keep = set(KEEP_IN_OUT)
        for k in survivors:
            o = passes[0][k]
            (out_dir / o.obj_name).write_bytes(o.obj)
            (out_dir / f"{k}.s").write_bytes(o.listing.encode("utf-8"))
            (out_dir / f"{k}.notes.txt").write_bytes(o.notes.encode("utf-8"))
            keep |= {o.obj_name, f"{k}.s", f"{k}.notes.txt"}
        for stale in sorted(out_dir.iterdir()):
            if stale.is_file() and stale.name not in keep:
                stale.unlink()
        (out_dir / MANIFEST_NAME).write_bytes(text_out.encode("utf-8"))
        print(f"wrote {len(survivors)} kernel(s), {len(drops)} dropped, e_type {ET_NAMES[etype]} -> "
              f"{out_dir.relative_to(ROOT) if out_dir.is_relative_to(ROOT) else out_dir}")
        return 0
    finally:
        shutil.rmtree(tmp_root, ignore_errors=True)


# =============================================================================== check
def check(corpus: Path) -> list[str]:
    """Hermetic verification of out/manifest.json (no WSL). Returns a list of problems."""
    errs: list[str] = []
    mpath = corpus / OUT_DIRNAME / MANIFEST_NAME
    if not mpath.is_file():
        return [f"missing {mpath.name}; run --build"]
    try:
        m = json.loads(mpath.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        return [f"{MANIFEST_NAME} is not JSON: {exc}"]
    if m.get("schema") != MANIFEST_SCHEMA:
        return [f"{MANIFEST_NAME}: schema {m.get('schema')!r} != {MANIFEST_SCHEMA}"]

    root = corpus.resolve()

    def inside(rel: str) -> Path | None:
        """The manifest is data: a path that is absolute or leaves the corpus directory is an error."""
        p = (root / rel).resolve()
        if Path(rel).is_absolute() or not p.is_relative_to(root):
            errs.append(f"path outside the corpus directory: {rel}")
            return None
        return p

    def verify(rel: str, want: str, text: bool) -> None:
        p = inside(rel)
        if p is None:
            return
        if not p.is_file():
            errs.append(f"missing {rel}")
        elif sha256_file(p, text) != want:
            errs.append(f"hash mismatch {rel}")

    for key in ("shim", "spec"):
        ent = m.get("inputs", {}).get(key) or {}
        verify(ent.get("path", f"<{key}>"), ent.get("sha256", ""), True)
    expected_out = set(KEEP_IN_OUT)
    names = []
    dropped = []
    try:
        for k in m.get("kernels", []):
            names.append(k["name"])
            verify(k["cl"]["path"], k["cl"]["sha256"], True)
            verify(k["object"]["path"], k["object"]["sha256"], False)
            verify(k["disasm"]["path"], k["disasm"]["sha256"], True)
            verify(k["notes"]["path"], k["notes"]["sha256"], True)
            expected_out |= {Path(k[x]["path"]).name for x in ("object", "disasm", "notes")}
            header = inside(k["ref"]["header"])
            if header is not None and not header.is_file():
                errs.append(f"missing reference header {k['ref']['header']}")
        for d in m.get("dropped", []):
            dropped.append(d["name"])
            verify(d["cl"], d["cl_sha256"], True)
            if not d.get("reasons"):
                errs.append(f"drop of {d['name']} has no reason")
    except (KeyError, TypeError) as exc:
        return errs + [f"{MANIFEST_NAME}: malformed kernel or drop entry ({exc!r})"]
    srcs = set(corpus_sources(corpus))
    if set(names) & set(dropped):
        errs.append(f"kernels both built and dropped: {sorted(set(names) & set(dropped))}")
    if set(names) | set(dropped) != srcs or len(names) + len(dropped) != len(srcs):
        errs.append(f"kernel set mismatch: kernels/*.cl {sorted(srcs)} vs manifest {sorted(names)} + dropped {sorted(dropped)}")
    present = {p.name for p in (corpus / OUT_DIRNAME).iterdir() if p.is_file()}
    if present - expected_out:
        errs.append(f"stale files in out/: {sorted(present - expected_out)}")
    return errs


# =============================================================================== main
def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--check", action="store_true", help="verify committed outputs (default; no WSL)")
    mode.add_argument("--probe", action="store_true", help="probe builtins/flags in WSL and print results")
    mode.add_argument("--build", action="store_true", help="probe + compile twice + validate + rewrite out/")
    ap.add_argument("--corpus-dir", type=Path, default=DEFAULT_CORPUS, help="default: tests/gpu_corpus")
    ap.add_argument("--wsl", default="wsl.exe", help="WSL launcher (default wsl.exe)")
    ap.add_argument("--distro", default=None, help="WSL distribution (default: the default distribution)")
    args = ap.parse_args(argv)
    corpus = args.corpus_dir.resolve()
    if not (corpus / SPEC_NAME).is_file():
        print(f"build_corpus: {SPEC_NAME} not found in the corpus directory", file=sys.stderr)
        return 2
    if not (args.probe or args.build):
        errs = check(corpus)
        for e in errs:
            print(f"FAIL {e}")
        if errs:
            print(f"build_corpus --check: {len(errs)} problem(s)")
            return 1
        m = json.loads((corpus / OUT_DIRNAME / MANIFEST_NAME).read_text(encoding="utf-8"))
        print(f"build_corpus --check: OK ({len(m['kernels'])} kernels, {len(m['dropped'])} dropped, "
              f"e_type {m['link']['e_type']})")
        return 0
    wsl = Wsl(args.wsl, args.distro)
    try:
        wsl.start_keepalive()
        return build(corpus, wsl, probe_only=args.probe)
    except EnvError as exc:
        print(f"build_corpus: {exc}", file=sys.stderr)
        return 2
    except CorpusError as exc:
        print(f"build_corpus: FAILED: {exc}", file=sys.stderr)
        return 1
    finally:
        wsl.stop_keepalive()
        print("reminder: the WSL VM keeps running after this tool and is benchmark noise; run "
              "`wsl --shutdown` yourself once no other WSL session needs it.")


if __name__ == "__main__":
    sys.exit(main())
