"""Generate the RDNA2 decoder tables (rdna2_isa_tables.inc) from AMD's machine-readable ISA XML.

Usage (python -I, stdlib only):
    gen_rdna2_tables.py --xml-dir third_party/amd_isa_xml --lock config/deps.lock.json \
                        --isa-header src/gpu_xlat/include/vi/gpu_xlat/isa.h --out <build>/rdna2_isa_tables.inc
    gen_rdna2_tables.py --xml <file> ...          (explicit file instead of the --architecture search)

Exit codes: 0 written, 1 refused / invalid input (message on stderr), 3 no XML for the architecture found.

Rules (docs/PHASE1_DESIGN.md, b2_decoder (1)):
  * the XML is found by its <Architecture><ArchitectureName> (default "AMD RDNA 2"), not by file name;
  * <!DOCTYPE and <!ENTITY are refused on the RAW bytes before any parsing (no DTD, no entity expansion); so are
    NUL bytes / UTF-16 / UTF-32 input, whose markup a byte search cannot see;
  * the file's sha256 must equal the member hash pinned in config/deps.lock.json (trust-on-first-use pin);
  * schema: third_party/GPUOpen-Tools__isa_spec_manager/documentation/spec_documentation.md;
  * output is deterministic (no timestamps, no absolute paths) and carries the source sha256, AMD's
    copyright line and the MIT licence text (<Document><License> is "MIT");
  * the output goes to the BUILD tree and is never committed until the owner confirms the licence.

Everything the generator does not understand is an error, never a silent skip: unknown encoding names, field
names or operand types, condition operators other than ==, !=, &&, .within, .notwithin, undefined condition
references, duplicate (encoding, opcode, condition) keys, identifiers outside the mask, and instruction
encodings whose opcode has no identifier. The few reviewed XML quirks are listed in CONDITION_ALIASES and
PREDEFINED_SKIPS, each with its reason.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import struct
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from pathlib import Path

GENERATOR_VERSION = 1
DEFAULT_ARCHITECTURE = "AMD RDNA 2"
MAX_XML_BYTES = 64 << 20
ARCH_PROBE_BYTES = 64 << 10
EXIT_OK, EXIT_ERROR, EXIT_ABSENT = 0, 1, 3

# Reviewed mapping of every RDNA2 <EncodingName> to (Family, Variant, sdst). A new name fails generation.
ENCODING_CLASSES: dict[str, tuple[str, str, bool]] = {
    "ENC_SOP1": ("SOP1", "Base", False),
    "ENC_SOPC": ("SOPC", "Base", False),
    "ENC_SOPP": ("SOPP", "Base", False),
    "ENC_SOPK": ("SOPK", "Base", False),
    "ENC_SOP2": ("SOP2", "Base", False),
    "ENC_SMEM": ("SMEM", "Base", False),
    "ENC_VOP1": ("VOP1", "Base", False),
    "ENC_VOPC": ("VOPC", "Base", False),
    "ENC_VOP2": ("VOP2", "Base", False),
    "ENC_VINTRP": ("VINTRP", "Base", False),
    "ENC_VOP3": ("VOP3", "Base", False),
    "ENC_VOP3P": ("VOP3P", "Base", False),
    "ENC_DS": ("DS", "Base", False),
    "ENC_MUBUF": ("MUBUF", "Base", False),
    "ENC_MTBUF": ("MTBUF", "Base", False),
    "ENC_MIMG": ("MIMG", "Base", False),
    "ENC_EXP": ("EXP", "Base", False),
    "ENC_FLAT": ("FLAT", "Base", False),
    "ENC_FLAT_GLBL": ("GLOBAL", "Base", False),
    "ENC_FLAT_SCRATCH": ("SCRATCH", "Base", False),
    "MIMG_NSA1": ("MIMG", "Nsa", False),
    "MIMG_NSA2": ("MIMG", "Nsa", False),
    "MIMG_NSA3": ("MIMG", "Nsa", False),
    "SOP1_INST_LITERAL": ("SOP1", "Literal", False),
    "SOP2_INST_LITERAL": ("SOP2", "Literal", False),
    "SOPC_INST_LITERAL": ("SOPC", "Literal", False),
    "SOPK_INST_LITERAL": ("SOPK", "Literal", False),
    "VOP3_INST_LITERAL": ("VOP3", "Literal", False),
    "VOP1_INST_LITERAL": ("VOP1", "Literal", False),
    "VOP1_VOP_SDWA": ("VOP1", "Sdwa", False),
    "VOP1_VOP_DPP8": ("VOP1", "Dpp8", False),
    "VOP1_VOP_DPP16": ("VOP1", "Dpp16", False),
    "VOP2_INST_LITERAL": ("VOP2", "Literal", False),
    "VOP2_VOP_SDWA": ("VOP2", "Sdwa", False),
    "VOP2_VOP_DPP8": ("VOP2", "Dpp8", False),
    "VOP2_VOP_DPP16": ("VOP2", "Dpp16", False),
    "VOP2_VOP_SDWA_SDST_ENC": ("VOP2", "Sdwa", True),
    "VOP3_SDST_ENC": ("VOP3", "Base", True),
    "VOP3_SDST_ENC_INST_LITERAL": ("VOP3", "Literal", True),
    "VOP3P_INST_LITERAL": ("VOP3P", "Literal", False),
    "VOPC_INST_LITERAL": ("VOPC", "Literal", False),
    "VOPC_VOP_SDWA_SDST_ENC": ("VOPC", "Sdwa", True),
}

# (encoding, condition name used by an instruction) -> condition defined by that encoding, with the reason.
CONDITION_ALIASES: dict[tuple[str, str], tuple[str, str]] = {
    ("ENC_VOP3", "Nothas_dpp16_Nothas_dpp8_Nothas_lit_0_Nothas_lit_1_Nothas_lit_2"): (
        "default",
        "used by V_MOVRELS_B32 / V_MOVRELSD_B32 / V_MOVRELSD_2_B32 but not defined by ENC_VOP3; ENC_VOP3 "
        "'default' already requires SRC0/SRC1/SRC2 != 255 (no literal) and VOP3 has no DPP form, so the "
        "Nothas_dpp terms are vacuous"),
}

# (operand type, predefined name) skipped because its value collides with another name of the same type.
PREDEFINED_SKIPS: dict[tuple[str, str], str] = {
    ("OPR_SMEM_OFFSET", "SRC_SIMM21"):
        "value 0 is also 's0'; the 21-bit immediate is the separate SMEM OFFSET field, not this SOFFSET value",
}

CONDITION_OPS = {"==": "Eq", "!=": "Ne", ".within": "In", ".notwithin": "NotIn"}
MAX_COND_VALUES = 6
MAX_OPERANDS = 8
MAX_ENCODING_BITS = 160

MIT_TEXT = """\
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom
the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
OR OTHER DEALINGS IN THE SOFTWARE."""


class GenError(Exception):
    """Refusal or invalid input; the message is printed and the tool exits 1."""


# ------------------------------------------------------------------------------------------- input gates
def refuse_dtd(data: bytes, label: str) -> None:
    # The byte search below only sees markup written in an ASCII-compatible encoding. expat also reads UTF-16/32
    # natively, where "<!DOCTYPE" is interleaved with NUL bytes, so such input (and any NUL byte, which no XML 1.0
    # document may contain) is refused first; 8-bit encodings must keep markup characters ASCII (expat rule).
    if data[:2] in (b"\xff\xfe", b"\xfe\xff") or b"\x00" in data:
        raise GenError(f"{label}: refused: NUL bytes / UTF-16 or UTF-32 encoding (only UTF-8 / ASCII XML is accepted)")
    low = data.lower()
    for marker in (b"<!doctype", b"<!entity"):
        pos = low.find(marker)
        if pos >= 0:
            raise GenError(f"{label}: refused: {marker.decode().upper()} at byte {pos} (no DTDs or entities allowed)")


_ARCH_RE = re.compile(rb"<Architecture>\s*<ArchitectureName>([^<]*)</ArchitectureName>")


def probe_architecture(path: Path) -> str | None:
    with path.open("rb") as f:
        head = f.read(ARCH_PROBE_BYTES)
    m = _ARCH_RE.search(head)
    return m.group(1).decode("utf-8", errors="replace").strip() if m else None


def find_xml(xml_dir: Path, architecture: str) -> Path | None:
    if not xml_dir.is_dir():
        return None
    hits = [p for p in sorted(xml_dir.glob("*.xml")) if probe_architecture(p) == architecture]
    if len(hits) > 1:
        raise GenError(f"{len(hits)} XML files declare <ArchitectureName>{architecture}</ArchitectureName>: "
                       + ", ".join(p.name for p in hits))
    return hits[0] if hits else None


def _iter_members(node):
    if isinstance(node, dict):
        members = node.get("members")
        if isinstance(members, list):
            for m in members:
                if isinstance(m, dict) and isinstance(m.get("name"), str) and isinstance(m.get("sha256"), str):
                    yield m
        for v in node.values():
            yield from _iter_members(v)
    elif isinstance(node, list):
        for v in node:
            yield from _iter_members(v)


def check_lock(lock_path: Path, file_name: str, digest: str) -> None:
    try:
        lock = json.loads(lock_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise GenError(f"cannot read the dependency lock {lock_path.name}: {e}") from None
    pinned = [m["sha256"].lower() for m in _iter_members(lock) if m["name"] == file_name]
    if not pinned:
        raise GenError(f"{file_name} has no pinned member hash in {lock_path.name} (run tools/fetch_deps.py)")
    if digest not in pinned:
        raise GenError(f"{file_name}: sha256 {digest} does not match the pinned member hash {pinned[0]}")


def read_isa_header_enum(header: Path, marker: str) -> list[str]:
    text = header.read_text(encoding="utf-8")
    m = re.search(rf"// {marker}_BEGIN\n(.*?)// {marker}_END", text, re.S)
    if not m:
        raise GenError(f"{header.name}: markers {marker}_BEGIN/END not found")
    names = re.findall(r"^\s*([A-Za-z_][A-Za-z0-9_]*),\s*$", m.group(1), re.M)
    if not names or names[0] != "None":
        raise GenError(f"{header.name}: {marker} enum must start with None")
    return names[1:]


# ------------------------------------------------------------------------------------------- model
@dataclass
class FieldDef:
    name: str
    ranges: list[tuple[int, int]]  # (offset, count) least-significant first
    pad_bits: int = 0
    pad_value: int = 0

    def bit_mask_dword0(self) -> int:
        m = 0
        for off, cnt in self.ranges:
            for b in range(off, off + cnt):
                if b < 32:
                    m |= 1 << b
        return m

    def place_dword0(self, value: int) -> int:
        """Bits of `value` (the concatenated field value, before padding) that land in dword 0."""
        out, shift = 0, 0
        for off, cnt in self.ranges:
            part = (value >> shift) & ((1 << cnt) - 1)
            for i in range(cnt):
                if off + i < 32 and (part >> i) & 1:
                    out |= 1 << (off + i)
            shift += cnt
        return out


@dataclass
class CondDef:
    name: str
    clauses: list[tuple[str, str, list[int]]]  # (field, op, values)


@dataclass
class EncodingDef:
    name: str
    order: int
    bits: int
    id_mask: int
    identifiers: list[int]
    fields: list[FieldDef]
    conditions: list[CondDef]
    family: str
    variant: str
    sdst: bool
    match_mask: int = 0
    doc_index: int = 0

    def field(self, name: str) -> FieldDef | None:
        for f in self.fields:
            if f.name == name:
                return f
        return None


@dataclass
class OperandDef:
    field: str | None
    type: str
    flags: int
    size_bits: int
    fmt: str


@dataclass
class InstEncDef:
    inst: int
    encoding: str
    condition: str | None  # None = always (encoding defines no conditions)
    opcode: int
    operands: list[OperandDef]
    doc_index: int


@dataclass
class InstructionDef:
    name: str
    flags: list[str]
    group: str
    subgroups: list[str]


@dataclass
class PredefRun:
    value: int
    count: int
    kind: str
    base: int
    name: str


@dataclass
class Model:
    architecture: str
    copyright: str
    license: str
    sensitivity: str
    schema_version: str
    release_date: str
    encodings: list[EncodingDef]
    instructions: list[InstructionDef]
    inst_encodings: list[InstEncDef]
    operand_types: dict[str, tuple[bool, list[PredefRun]]]
    data_formats: list[str]
    stats: dict[str, int] = field(default_factory=dict)


OP_INPUT, OP_OUTPUT, OP_IMPLICIT, OP_ENCODED, OP_LANEMASK = 1, 2, 4, 8, 16


def _int(node: ET.Element | None, what: str) -> int:
    if node is None or node.text is None:
        raise GenError(f"missing {what}")
    radix = int(node.get("Radix", "10"))
    try:
        return int(node.text.strip(), radix)
    except ValueError:
        raise GenError(f"bad {what}: {node.text!r}") from None


def _text(node: ET.Element, tag: str, what: str) -> str:
    t = node.findtext(tag)
    if t is None:
        raise GenError(f"missing <{tag}> in {what}")
    return t.strip()


def _bool_attr(node: ET.Element, name: str) -> bool:
    v = node.get(name, "false").strip().lower()
    if v not in ("true", "false"):
        raise GenError(f"attribute {name}={v!r} is not true/false")
    return v == "true"


def _parse_field(f: ET.Element, enc: str) -> FieldDef:
    name = _text(f, "FieldName", f"field of {enc}")
    if _bool_attr(f, "IsConditional"):
        raise GenError(f"{enc}.{name}: IsConditional fields are not supported")
    layout = f.find("BitLayout")
    if layout is None:
        raise GenError(f"{enc}.{name}: no <BitLayout>")
    ranges = []
    pad_bits = pad_value = 0
    for rg in sorted(layout.findall("Range"), key=lambda r: int(r.get("Order", "0"))):
        off = _int(rg.find("BitOffset"), f"{enc}.{name} BitOffset")
        cnt = _int(rg.find("BitCount"), f"{enc}.{name} BitCount")
        if not (1 <= cnt <= 32) or off < 0 or off + cnt > MAX_ENCODING_BITS:
            raise GenError(f"{enc}.{name}: range ({off}, {cnt}) out of bounds")
        ranges.append((off, cnt))
        pad = rg.find("Padding")
        if pad is not None:
            if pad_bits:
                raise GenError(f"{enc}.{name}: more than one <Padding>")
            pad_bits = _int(pad.find("BitCount"), f"{enc}.{name} Padding BitCount")
            pad_value = _int(pad.find("Value"), f"{enc}.{name} Padding Value")
            if not (0 < pad_bits <= 8) or pad_value >> pad_bits:
                raise GenError(f"{enc}.{name}: unsupported padding ({pad_bits}, {pad_value})")
    if not 1 <= len(ranges) <= 2:
        raise GenError(f"{enc}.{name}: {len(ranges)} ranges (1 or 2 supported)")
    if sum(c for _, c in ranges) + pad_bits > 32:
        raise GenError(f"{enc}.{name}: wider than 32 bits")
    return FieldDef(name, ranges, pad_bits, pad_value)


def _cond_field(node: ET.Element, enc: EncodingDef) -> str:
    # (.fieldderef (.fieldderef INST <ENC>) FIELD)
    if node.tag != "op" or node.get("type") != ".fieldderef":
        raise GenError(f"{enc.name}: condition operand is not a field reference")
    kids = [k for k in node if k.tag != "ty"]
    if len(kids) != 2 or kids[1].tag != "id":
        raise GenError(f"{enc.name}: malformed .fieldderef")
    inner = kids[0]
    if inner.tag != "op" or inner.get("type") != ".fieldderef":
        raise GenError(f"{enc.name}: field reference without an instruction namespace")
    fname = kids[1].get("val", "")
    if enc.field(fname) is None:
        raise GenError(f"{enc.name}: condition references field {fname!r} that the encoding does not have")
    return fname


def _cond_lits(node: ET.Element, enc: EncodingDef) -> list[int]:
    if node.tag == "lit":
        return [int(node.get("val", ""), 0)]
    if node.tag == "op" and node.get("type") == ".cons_array":
        vals = [int(k.get("val", ""), 0) for k in node if k.tag == "lit"]
        if len(vals) != len([k for k in node if k.tag != "ty"]):
            raise GenError(f"{enc.name}: .cons_array with non-literal members")
        return vals
    raise GenError(f"{enc.name}: unsupported condition literal <{node.tag} {node.attrib}>")


def _compile_condition(expr: ET.Element, enc: EncodingDef, cname: str) -> list[tuple[str, str, list[int]]]:
    kids = [k for k in expr if k.tag != "ty"]
    if len(kids) != 1:
        raise GenError(f"{enc.name}.{cname}: expression must have exactly one root")
    out: list[tuple[str, str, list[int]]] = []

    def walk(n: ET.Element) -> None:
        if n.tag == "lit":
            if n.get("val") == "1":
                return  # constant true
            raise GenError(f"{enc.name}.{cname}: constant {n.get('val')!r} condition")
        if n.tag != "op":
            raise GenError(f"{enc.name}.{cname}: unsupported node <{n.tag}>")
        t = n.get("type")
        args = [k for k in n if k.tag != "ty"]
        if t == "&&":
            for a in args:
                walk(a)
            return
        if t not in CONDITION_OPS or len(args) != 2:
            raise GenError(f"{enc.name}.{cname}: unsupported condition operator {t!r}")
        vals = _cond_lits(args[1], enc)
        if not 1 <= len(vals) <= MAX_COND_VALUES or any(not 0 <= v < 1 << 16 for v in vals):
            raise GenError(f"{enc.name}.{cname}: condition values {vals} out of range")
        if t in ("==", "!=") and len(vals) != 1:
            raise GenError(f"{enc.name}.{cname}: {t} with {len(vals)} values")
        out.append((_cond_field(args[0], enc), CONDITION_OPS[t], vals))

    walk(kids[0])
    return out


def _classify_value(name: str) -> tuple[str, int]:
    m = re.fullmatch(r"s(\d+)", name)
    if m:
        return "Sgpr", int(m.group(1))
    m = re.fullmatch(r"v(\d+)", name)
    if m:
        return "Vgpr", int(m.group(1))
    if re.fullmatch(r"-?\d+", name):
        return "InlineInt", int(name)
    if re.fullmatch(r"-?\d+\.\d+", name):
        return "InlineFloat", struct.unpack("<I", struct.pack("<f", float(name)))[0]
    if name == "SRC_LITERAL":
        return "LiteralMarker", 0
    return "Special", 0


def _compress_runs(type_name: str, values: list[tuple[int, str]]) -> list[PredefRun]:
    runs: list[PredefRun] = []
    seen: dict[int, str] = {}
    for value, name in sorted(values, key=lambda vn: vn[0]):
        if not 0 <= value < 1 << 16:
            raise GenError(f"{type_name}: predefined value {value} out of range")
        if value in seen:
            raise GenError(f"{type_name}: value {value} defined twice ({seen[value]!r}, {name!r})")
        seen[value] = name
        kind, base = _classify_value(name)
        last = runs[-1] if runs else None
        if (last is not None and kind in ("Sgpr", "Vgpr") and last.kind == kind
                and last.value + last.count == value and last.base + last.count == base):
            last.count += 1
            continue
        runs.append(PredefRun(value, 1, kind, base, name))
    return runs


def build_model(root: ET.Element, field_ids: list[str], type_ids: list[str]) -> Model:
    if root.tag != "Spec":
        raise GenError(f"root element is <{root.tag}>, expected <Spec>")
    doc = root.find("Document")
    isa = root.find("ISA")
    if doc is None or isa is None:
        raise GenError("missing <Document> or <ISA>")
    arch = isa.find("Architecture")
    architecture = _text(arch, "ArchitectureName", "Architecture") if arch is not None else ""

    # ---- encodings
    encodings: list[EncodingDef] = []
    enc_by_name: dict[str, EncodingDef] = {}
    xml_encs = isa.find("Encodings")
    if xml_encs is None:
        raise GenError("missing <Encodings>")
    for doc_index, e in enumerate(xml_encs.findall("Encoding")):
        name = _text(e, "EncodingName", "Encoding")
        if name in enc_by_name:
            raise GenError(f"encoding {name} defined twice")
        if name not in ENCODING_CLASSES:
            raise GenError(f"unknown encoding {name!r}: review it and add it to ENCODING_CLASSES")
        family, variant, sdst = ENCODING_CLASSES[name]
        bits = _int(e.find("BitCount"), f"{name} BitCount")
        if bits % 32 or not 32 <= bits <= MAX_ENCODING_BITS:
            raise GenError(f"{name}: BitCount {bits} unsupported")
        id_mask = _int(e.find("EncodingIdentifierMask"), f"{name} mask")
        if id_mask >> 32:
            raise GenError(f"{name}: identifier mask reaches beyond the first dword")
        ids_node = e.find("EncodingIdentifiers")
        identifiers = [_int(i, f"{name} identifier") for i in (ids_node if ids_node is not None else [])]
        if any(i >> 32 for i in identifiers):
            raise GenError(f"{name}: identifier beyond the first dword")
        mf = e.find("MicrocodeFormat")
        bm = mf.find("BitMap") if mf is not None else None
        if bm is None:
            raise GenError(f"{name}: no <MicrocodeFormat><BitMap>")
        fields = [_parse_field(f, name) for f in bm.findall("Field")]
        for f in fields:
            if f.name not in field_ids:
                raise GenError(f"{name}: field {f.name!r} is not a vi::gpu_xlat::isa::FieldId (add it to isa.h)")
            if any(off + cnt > bits for off, cnt in f.ranges):
                raise GenError(f"{name}.{f.name}: beyond the {bits}-bit encoding")
        if len({f.name for f in fields}) != len(fields):
            raise GenError(f"{name}: duplicate field names")
        order = int(e.get("Order", "0"))
        enc = EncodingDef(name, order, bits, id_mask, identifiers, fields, [], family, variant, sdst,
                          doc_index=doc_index)
        conds = e.find("EncodingConditions")
        for c in (conds if conds is not None else []):
            cname = _text(c, "ConditionName", f"{name} condition")
            expr = c.find("CondtionExpression")  # sic: the schema's spelling
            if expr is None:
                expr = c.find("ConditionExpression")
            if expr is None:
                raise GenError(f"{name}.{cname}: no expression")
            if any(x.name == cname for x in enc.conditions):
                raise GenError(f"{name}: condition {cname} defined twice")
            enc.conditions.append(CondDef(cname, _compile_condition(expr, enc, cname)))
        op = enc.field("OP")
        enc.match_mask = id_mask | (op.bit_mask_dword0() if op else 0)
        for i in identifiers:
            if i & ~enc.match_mask & 0xFFFFFFFF:
                raise GenError(f"{name}: identifier 0x{i:08x} has bits outside the match mask 0x{enc.match_mask:08x}")
        enc.identifiers = sorted(set(identifiers))
        encodings.append(enc)
        enc_by_name[name] = enc
    if len({e.order for e in encodings}) != len(encodings):
        raise GenError("two encodings share an Order")
    encodings.sort(key=lambda x: (x.order, x.doc_index))

    # ---- data formats
    df_node = isa.find("DataFormats")
    data_formats = sorted({_text(df, "DataFormatName", "DataFormat") for df in df_node.findall("DataFormat")}
                          if df_node is not None else set())

    # ---- operand types
    operand_types: dict[str, tuple[bool, list[PredefRun]]] = {}
    used_skips: set[tuple[str, str]] = set()
    for ot in (isa.find("OperandTypes") if isa.find("OperandTypes") is not None else []):
        tname = _text(ot, "OperandTypeName", "OperandType")
        if tname not in type_ids:
            raise GenError(f"operand type {tname!r} is not a vi::gpu_xlat::isa::OperandTypeId (add it to isa.h)")
        if tname in operand_types:
            raise GenError(f"operand type {tname} defined twice")
        values = []
        pv = ot.find("OperandPredefinedValues")
        for v in (pv if pv is not None else []):
            vname = _text(v, "Name", f"{tname} value")
            if (tname, vname) in PREDEFINED_SKIPS:
                used_skips.add((tname, vname))
                continue
            values.append((_int(v.find("Value"), f"{tname}.{vname}"), vname))
        operand_types[tname] = (_bool_attr(ot, "IsPartitioned"), _compress_runs(tname, values))
    # A reviewed skip whose operand type exists but no longer has that name is stale.
    stale = [k for k in PREDEFINED_SKIPS if k[0] in operand_types and k not in used_skips]
    if stale:
        raise GenError(f"PREDEFINED_SKIPS entries no longer apply: {stale}")

    # ---- instructions
    instructions: list[InstructionDef] = []
    inst_encs: list[InstEncDef] = []
    keys: set[tuple[str, int, str | None]] = set()
    used_aliases: set[tuple[str, str]] = set()
    xml_insts = isa.find("Instructions")
    if xml_insts is None:
        raise GenError("missing <Instructions>")
    doc_index = 0
    for ins in xml_insts.findall("Instruction"):
        iname = _text(ins, "InstructionName", "Instruction")
        flags_node = ins.find("InstructionFlags")
        flags = []
        for tag, flag in (("IsBranch", "Branch"), ("IsConditionalBranch", "ConditionalBranch"),
                          ("IsIndirectBranch", "IndirectBranch"), ("IsProgramTerminator", "ProgramTerminator"),
                          ("IsImmediatelyExecuted", "ImmediatelyExecuted")):
            v = (flags_node.findtext(tag) if flags_node is not None else None) or "FALSE"
            if v.strip().upper() not in ("TRUE", "FALSE"):
                raise GenError(f"{iname}: {tag}={v!r}")
            if v.strip().upper() == "TRUE":
                flags.append(flag)
        fg = ins.find("FunctionalGroup")
        group = (fg.findtext("Name") or "").strip() if fg is not None else ""
        subgroups = [s.text.strip() for s in fg.iter("Subgroup") if s.text] if fg is not None else []
        if "ATOMIC" in subgroups:
            flags.append("Atomic")
        inst_index = len(instructions)
        instructions.append(InstructionDef(iname, flags, group, subgroups))
        for ie in ins.find("InstructionEncodings") if ins.find("InstructionEncodings") is not None else []:
            ename = _text(ie, "EncodingName", f"{iname} encoding")
            enc = enc_by_name.get(ename)
            if enc is None:
                raise GenError(f"{iname}: unknown encoding {ename}")
            cname = (ie.findtext("EncodingCondition") or ie.findtext("ConditionName") or "").strip()
            cond: str | None
            if not enc.conditions:
                if cname not in ("", "default"):
                    raise GenError(f"{iname}/{ename}: condition {cname!r} but the encoding defines none")
                cond = None
            elif any(c.name == cname for c in enc.conditions):
                cond = cname
            elif (ename, cname) in CONDITION_ALIASES:
                cond = CONDITION_ALIASES[(ename, cname)][0]
                used_aliases.add((ename, cname))
                if not any(c.name == cond for c in enc.conditions):
                    raise GenError(f"CONDITION_ALIASES target {ename}.{cond} does not exist")
            else:
                raise GenError(f"{iname}/{ename}: condition {cname!r} is not defined by the encoding")
            opcode = _int(ie.find("Opcode"), f"{iname} opcode")
            key = (ename, opcode, cond)
            if key in keys:
                raise GenError(f"{iname}: duplicate (encoding, opcode, condition) {key}")
            keys.add(key)
            ops: list[OperandDef] = []
            ops_node = ie.find("Operands")
            for o in sorted(ops_node if ops_node is not None else [], key=lambda n: int(n.get("Order", "0"))):
                fname = o.findtext("FieldName")
                fname = fname.strip() if fname else None
                otype = _text(o, "OperandType", f"{iname} operand")
                fmt = _text(o, "DataFormatName", f"{iname} operand")
                size = _int(o.find("OperandSize"), f"{iname} operand size")
                fl = 0
                fl |= OP_INPUT if _bool_attr(o, "Input") else 0
                fl |= OP_OUTPUT if _bool_attr(o, "Output") else 0
                fl |= OP_IMPLICIT if _bool_attr(o, "IsImplicit") else 0
                fl |= OP_ENCODED if _bool_attr(o, "IsBinaryMicrocodeRequired") else 0
                fl |= OP_LANEMASK if fmt == "FMT_NUM_M64" else 0
                if otype not in operand_types:
                    raise GenError(f"{iname}: operand type {otype} is not defined by <OperandTypes>")
                if fmt not in data_formats:
                    raise GenError(f"{iname}: data format {fmt} is not defined by <DataFormats>")
                if not 0 < size < 1 << 16:
                    raise GenError(f"{iname}: operand size {size}")
                if fname is None:
                    if not (fl & OP_IMPLICIT or not fl & OP_ENCODED):
                        raise GenError(f"{iname}/{ename}: encoded operand without a field")
                else:
                    if fl & OP_IMPLICIT:
                        raise GenError(f"{iname}/{ename}: implicit operand with field {fname}")
                    if not fl & OP_ENCODED:
                        # The decoder reads a field only for encoded operands; it would print a fixed value instead.
                        raise GenError(f"{iname}/{ename}: operand field {fname} is not IsBinaryMicrocodeRequired")
                    if enc.field(fname) is None:
                        raise GenError(f"{iname}/{ename}: operand field {fname} is not in the encoding")
                ops.append(OperandDef(fname, otype, fl, size, fmt))
            if len(ops) > MAX_OPERANDS:
                raise GenError(f"{iname}/{ename}: {len(ops)} operands (max {MAX_OPERANDS})")
            inst_encs.append(InstEncDef(inst_index, ename, cond, opcode, ops, doc_index))
            doc_index += 1
    # A reviewed alias whose encoding exists but that no instruction uses any more is stale.
    unused = {k for k in CONDITION_ALIASES if k[0] in enc_by_name} - used_aliases
    if unused:
        raise GenError(f"CONDITION_ALIASES entries no longer used: {sorted(unused)}")

    # ---- cross checks: every instruction encoding's opcode has an identifier, every identifier an instruction
    by_enc: dict[str, list[InstEncDef]] = {}
    for ie in inst_encs:
        by_enc.setdefault(ie.encoding, []).append(ie)
    for enc in encodings:
        op = enc.field("OP")
        ies = by_enc.get(enc.name, [])
        if op is None:
            if enc.family != "EXP":
                raise GenError(f"{enc.name}: no OP field")
            if any(ie.opcode != 0 for ie in ies):
                raise GenError(f"{enc.name}: opcode without an OP field")
            continue
        opm = op.bit_mask_dword0()
        idset = {i & opm for i in enc.identifiers}
        for ie in ies:
            if op.place_dword0(ie.opcode) not in idset:
                raise GenError(f"{instructions[ie.inst].name}/{enc.name}: opcode {ie.opcode} has no identifier")
        have = {op.place_dword0(ie.opcode) for ie in ies}
        orphans = [i for i in enc.identifiers if i & opm not in have]
        if orphans:
            raise GenError(f"{enc.name}: identifiers without an instruction: {[hex(i) for i in orphans[:8]]}")

    def get(tag: str) -> str:
        return (doc.findtext(tag) or "").strip()

    model = Model(architecture, get("Copyright"), get("License"), get("Sensitivity"), get("SchemaVersion"),
                  get("ReleaseDate"), encodings, instructions, inst_encs, operand_types, data_formats)
    model.stats = {"encodings": len(encodings), "instructions": len(instructions),
                   "instruction_encodings": len(inst_encs), "operand_types": len(operand_types)}
    return model


# ------------------------------------------------------------------------------------------- emission
def cstr(s: str | None) -> str:
    if s is None:
        return "nullptr"
    out = []
    for ch in s:
        o = ord(ch)
        if ch in ('"', "\\"):
            out.append("\\" + ch)
        elif 0x20 <= o < 0x7F:
            out.append(ch)
        else:
            for b in ch.encode("utf-8"):
                out.append(f"\\x{b:02x}\"\"")
    return '"' + "".join(out) + '"'


def comment_line(s: str, what: str) -> str:
    """XML text placed in a // comment must stay on that line (a newline would turn the rest into C++ code)."""
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in s):
        raise GenError(f"{what} contains control characters (line breaks): refused for the generated header")
    return s


def emit(model: Model, type_ids: list[str], source_file: str, digest: str) -> str:
    for what, val in (("<ArchitectureName>", model.architecture), ("<SchemaVersion>", model.schema_version),
                      ("<ReleaseDate>", model.release_date), ("<Sensitivity>", model.sensitivity),
                      ("<License>", model.license), ("<Copyright>", model.copyright), ("file name", source_file)):
        comment_line(val, what)
    L: list[str] = []
    w = L.append
    w("// rdna2_isa_tables.inc -- GENERATED by tools/gen_rdna2_tables.py "
      f"(generator version {GENERATOR_VERSION}). Do not edit. Do not commit:")
    w("// the tables are derived from AMD's ISA XML and stay in the build tree until the owner confirms the")
    w("// licence (docs/PHASE1_DESIGN.md, b2_decoder (1)).")
    w("//")
    w(f"// Source file:     {source_file}")
    w(f"// Source sha256:   {digest}")
    w(f"// Architecture:    {model.architecture}")
    w(f"// Schema version:  {model.schema_version}   Release date: {model.release_date}")
    w(f"// Sensitivity:     {model.sensitivity}")
    w(f"// <License>:       {model.license}")
    w("//")
    w(f"// {model.copyright}")
    w("//")
    for line in MIT_TEXT.splitlines():
        w(("// " + line).rstrip())
    w("//")
    w("// Statistics: " + ", ".join(f"{k} {v}" for k, v in model.stats.items()))
    w("")
    w("namespace vi::gpu_xlat::isa::generated {")
    w("")

    # fields, conditions, clauses, identifiers per encoding (in decode order)
    fields_out: list[str] = []
    clauses_out: list[str] = []
    conds_out: list[str] = []
    ids_out: list[int] = []
    enc_rows: list[str] = []
    ie_rows: list[str] = []
    ops_out: list[str] = []
    ops_index: dict[tuple, int] = {}
    fmt_index = {name: i for i, name in enumerate(model.data_formats)}
    enc_index = {e.name: i for i, e in enumerate(model.encodings)}
    cond_abs: dict[tuple[str, str], int] = {}
    by_enc: dict[str, list[InstEncDef]] = {}
    for ie in model.inst_encodings:
        by_enc.setdefault(ie.encoding, []).append(ie)

    for e in model.encodings:
        first_field = len(fields_out)
        for f in e.fields:
            r = f.ranges + [(0, 0)] * (2 - len(f.ranges))
            fields_out.append(f"{{FieldId::{f.name}, {len(f.ranges)}, {{{{{r[0][0]}, {r[0][1]}}}, "
                              f"{{{r[1][0]}, {r[1][1]}}}}}, {f.pad_bits}, {f.pad_value}}}")
        first_cond = len(conds_out)
        for c in e.conditions:
            cond_abs[(e.name, c.name)] = len(conds_out)
            first_clause = len(clauses_out)
            for fname, op, vals in c.clauses:
                padded = vals + [0] * (MAX_COND_VALUES - len(vals))
                clauses_out.append(f"{{FieldId::{fname}, CondOp::{op}, {len(vals)}, "
                                   f"{{{', '.join(str(v) for v in padded)}}}}}")
            conds_out.append(f"{{{cstr(c.name)}, {first_clause}, {len(c.clauses)}}}")
        first_id = len(ids_out)
        ids_out.extend(e.identifiers)
        ies = sorted(by_enc.get(e.name, []), key=lambda x: (x.opcode, x.doc_index))
        first_ie = len(ie_rows)
        for ie in ies:
            key = tuple((o.field, o.type, o.flags, o.size_bits, o.fmt) for o in ie.operands)
            if key not in ops_index:
                ops_index[key] = len(ops_out)
                for o in ie.operands:
                    ops_out.append(f"{{FieldId::{o.field or 'None'}, OperandTypeId::{o.type}, 0x{o.flags:02x}u, "
                                   f"{o.size_bits}, {fmt_index[o.fmt]}}}")
            cond = "kConditionAlways" if ie.condition is None else str(cond_abs[(e.name, ie.condition)])
            ie_rows.append(f"{{{ie.inst}, {enc_index[e.name]}, {ie.opcode}, {cond}, {ops_index[key]}, "
                           f"{len(ie.operands)}}}")
        enc_rows.append(
            f"{{{cstr(e.name)}, Family::{e.family}, Variant::{e.variant}, {'true' if e.sdst else 'false'}, "
            f"{e.order}, {e.bits}, 0x{e.match_mask:08x}u, {first_id}, {len(e.identifiers)}, {first_field}, "
            f"{len(e.fields)}, {first_cond}, {len(e.conditions)}, {first_ie}, {len(ies)}}}")

    def array(ctype: str, name: str, rows: list[str]) -> None:
        if not rows:
            raise GenError(f"generated table {name} would be empty")
        w(f"constexpr {ctype} {name}[] = {{")
        for row in rows:
            w(f"    {row},")
        w("};")
        w("")

    array("Field", "kFields", fields_out)
    array("CondClause", "kClauses", clauses_out)
    array("Condition", "kConditions", conds_out)
    array("uint32_t", "kIdentifiers", [f"0x{i:08x}u" for i in ids_out])
    array("Encoding", "kEncodings", enc_rows)
    inst_rows = []
    for i in model.instructions:
        fl = " | ".join(f"inst_flag::{f}" for f in i.flags) or "0"
        inst_rows.append(f"{{{cstr(i.name)}, static_cast<uint16_t>({fl}), {cstr(i.group)}, "
                         f"{cstr('|'.join(i.subgroups))}}}")
    array("InstructionInfo", "kInstructions", inst_rows)
    array("OperandSpec", "kOperands", ops_out)
    array("InstEncoding", "kInstEncodings", ie_rows)
    array("const char*", "kDataFormats", [cstr(d) for d in model.data_formats])
    run_rows: list[str] = []
    type_rows: list[str] = ["{nullptr, 0, 0, false}"]  # OperandTypeId::None
    for t in type_ids:
        if t not in model.operand_types:
            type_rows.append("{nullptr, 0, 0, false}")
            continue
        partitioned, runs = model.operand_types[t]
        first = len(run_rows)
        for r in runs:
            base = f"static_cast<int32_t>(0x{r.base:08x}u)" if r.kind == "InlineFloat" else str(r.base)
            run_rows.append(f"{{{r.value}, {r.count}, ValueKind::{r.kind}, {base}, {cstr(r.name)}}}")
        type_rows.append(f"{{{cstr(t)}, {first}, {len(runs)}, {'true' if partitioned else 'false'}}}")
    array("PredefRun", "kPredefined", run_rows)
    array("OperandTypeInfo", "kOperandTypes", type_rows)
    w(f"static_assert(std::size(kOperandTypes) == kOperandTypeCount);")
    w("")
    w("constexpr Tables kTables{")
    for name, val in (("architecture", model.architecture), ("source_file", source_file),
                      ("source_sha256", digest), ("copyright", model.copyright), ("license", model.license),
                      ("sensitivity", model.sensitivity), ("schema_version", model.schema_version),
                      ("release_date", model.release_date)):
        w(f"    {cstr(val)},  // {name}")
    for arr in ("kEncodings", "kIdentifiers", "kFields", "kClauses", "kConditions", "kInstructions",
                "kInstEncodings", "kOperands", "kDataFormats", "kPredefined", "kOperandTypes"):
        w(f"    std::span{{{arr}}},")
    w("};")
    w("")
    w("}  // namespace vi::gpu_xlat::isa::generated")
    return "\n".join(L) + "\n"


# ------------------------------------------------------------------------------------------- main
def generate(xml_path: Path, lock_path: Path, header: Path, architecture: str) -> str:
    st = xml_path.stat()
    if st.st_size > MAX_XML_BYTES:
        raise GenError(f"{xml_path.name}: {st.st_size} bytes exceeds the {MAX_XML_BYTES}-byte limit")
    data = xml_path.read_bytes()
    refuse_dtd(data, xml_path.name)
    digest = hashlib.sha256(data).hexdigest()
    check_lock(lock_path, xml_path.name, digest)
    field_ids = read_isa_header_enum(header, "VI_ISA_FIELD_IDS")
    type_ids = read_isa_header_enum(header, "VI_ISA_OPERAND_TYPES")
    try:
        root = ET.fromstring(data)
    except ET.ParseError as e:
        raise GenError(f"{xml_path.name}: XML parse error: {e}") from None
    model = build_model(root, field_ids, type_ids)
    if model.architecture != architecture:
        raise GenError(f"{xml_path.name}: <ArchitectureName> is {model.architecture!r}, expected {architecture!r}")
    return emit(model, type_ids, xml_path.name, digest)


def write_atomic(out: Path, text: str) -> None:
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + f".tmp-{os.getpid()}")
    tmp.write_bytes(text.encode("utf-8"))
    os.replace(tmp, out)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--xml-dir", type=Path, help="directory searched for the XML by <ArchitectureName>")
    src.add_argument("--xml", type=Path, help="explicit XML file")
    ap.add_argument("--lock", type=Path, required=True, help="config/deps.lock.json (pinned member hashes)")
    ap.add_argument("--isa-header", type=Path, required=True, help="src/gpu_xlat/include/vi/gpu_xlat/isa.h")
    ap.add_argument("--out", type=Path, required=True, help="output .inc (build tree)")
    ap.add_argument("--architecture", default=DEFAULT_ARCHITECTURE)
    args = ap.parse_args(argv)
    try:
        if args.xml is not None:
            if not args.xml.is_file():
                print(f"gen_rdna2_tables: {args.xml.name} not found (run tools/fetch_deps.py)", file=sys.stderr)
                return EXIT_ABSENT
            xml_path = args.xml
        else:
            found = find_xml(args.xml_dir, args.architecture)
            if found is None:
                print(f"gen_rdna2_tables: no XML with <ArchitectureName>{args.architecture}</ArchitectureName> "
                      f"(run tools/fetch_deps.py)", file=sys.stderr)
                return EXIT_ABSENT
            xml_path = found
        text = generate(xml_path, args.lock, args.isa_header, args.architecture)
        write_atomic(args.out, text)
    except GenError as e:
        print(f"gen_rdna2_tables: {e}", file=sys.stderr)
        return EXIT_ERROR
    print(f"gen_rdna2_tables: wrote {args.out.name} from {xml_path.name}")
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
