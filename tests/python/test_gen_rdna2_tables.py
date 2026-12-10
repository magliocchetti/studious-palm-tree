"""Tests for tools/gen_rdna2_tables.py (b2_decoder table generator).

Hermetic: a small synthetic XML in the AMD schema (third_party/GPUOpen-Tools__isa_spec_manager/documentation/
spec_documentation.md) with its own lock file, plus one optional run on the real pinned RDNA2 XML when it has
been fetched (skipped otherwise). Checks: DOCTYPE / ENTITY refused on the raw bytes, the sha256 pin, the
architecture-name search, the golden .inc for the synthetic XML, determinism, and refusal of everything the
generator does not understand.
"""
from __future__ import annotations

import hashlib
import importlib.util
import json
import sys
from pathlib import Path

import pytest

from conftest import REPO, run_script

TOOL = REPO / "tools" / "gen_rdna2_tables.py"
ISA_H = REPO / "src" / "gpu_xlat" / "include" / "vi" / "gpu_xlat" / "isa.h"
REAL_XML_DIR = REPO / "third_party" / "amd_isa_xml"
REAL_LOCK = REPO / "config" / "deps.lock.json"


def _load_tool():
    spec = importlib.util.spec_from_file_location("vi_gen_rdna2_tables_under_test", TOOL)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    sys.modules[spec.name] = mod  # dataclasses resolve annotations through sys.modules
    spec.loader.exec_module(mod)
    return mod


gen = _load_tool()


def _field(name: str, count: int, offset: int) -> str:
    return (f"<Field IsConditional=\"false\"><FieldName>{name}</FieldName><BitLayout RangeCount=\"1\">"
            f"<Range Order=\"0\"><BitCount>{count}</BitCount><BitOffset>{offset}</BitOffset></Range>"
            f"</BitLayout></Field>")


def _deref(enc: str, field: str) -> str:
    return (f"<op type=\".fieldderef\"><op type=\".fieldderef\"><id val=\"INST\"/><id val=\"{enc}\"/></op>"
            f"<id val=\"{field}\"/></op>")


def _operand(field: str | None, typ: str, fmt: str, size: int, io: str, implicit: bool = False) -> str:
    f = f"<FieldName>{field}</FieldName>" if field else ""
    return (f"<Operand Input=\"{'true' if 'I' in io else 'false'}\" Output=\"{'true' if 'O' in io else 'false'}\" "
            f"IsImplicit=\"{'true' if implicit else 'false'}\" IsBinaryMicrocodeRequired=\"true\" Order=\"1\">"
            f"{f}<DataFormatName>{fmt}</DataFormatName><OperandType>{typ}</OperandType>"
            f"<OperandSize>{size}</OperandSize></Operand>")


SOP1_FIELDS = _field("ENCODING", 9, 23) + _field("OP", 8, 8) + _field("SDST", 7, 16) + _field("SSRC0", 8, 0)
SOP1_DEFAULT = f"<op type=\"!=\">{_deref('SOP1', 'SSRC0')}<lit val=\"255\"/></op>"
SOP1_HAS_LIT = f"<op type=\"==\">{_deref('SOP1', 'SSRC0')}<lit val=\"255\"/></op>"


def synthetic_xml(arch: str = "AMD RDNA 2", sop1_condition: str = SOP1_DEFAULT, extra_encoding: str = "",
                  smov_condition: str = "default", sop1_extra_field: str = "", snop_opcode: int = 0,
                  prolog: str = "") -> str:
    """Two SOPP instructions, S_MOV_B32 in ENC_SOP1 and SOP1_INST_LITERAL, three operand types."""
    return (
        f"{prolog}<Spec><Document><Copyright>Copyright (c) 2026 Synthetic test data.</Copyright>"
        "<Sensitivity>Test.</Sensitivity><License>MIT</License><ReleaseDate>2026-01-01</ReleaseDate>"
        "<SchemaVersion>1.1.1</SchemaVersion></Document><ISA>"
        f"<Architecture><ArchitectureName>{arch}</ArchitectureName><ArchitectureId>6</ArchitectureId></Architecture>"
        "<Encodings>"
        "<Encoding Order=\"-1\"><EncodingName>ENC_SOP1</EncodingName><BitCount>32</BitCount>"
        "<EncodingIdentifierMask Radix=\"2\">11111111100000001111111100000000</EncodingIdentifierMask>"
        "<EncodingIdentifiers><EncodingIdentifier Radix=\"2\">10111110100000000000001100000000</EncodingIdentifier>"
        "</EncodingIdentifiers><EncodingConditions><EncodingCondition><ConditionName>default</ConditionName>"
        f"<CondtionExpression>{sop1_condition}</CondtionExpression></EncodingCondition></EncodingConditions>"
        f"<MicrocodeFormat><BitMap>{SOP1_FIELDS}{sop1_extra_field}</BitMap></MicrocodeFormat></Encoding>"
        "<Encoding Order=\"1\"><EncodingName>ENC_SOPP</EncodingName><BitCount>32</BitCount>"
        "<EncodingIdentifierMask Radix=\"2\">11111111111111110000000000000000</EncodingIdentifierMask>"
        "<EncodingIdentifiers><EncodingIdentifier Radix=\"2\">10111111100000000000000000000000</EncodingIdentifier>"
        "<EncodingIdentifier Radix=\"2\">10111111100000010000000000000000</EncodingIdentifier></EncodingIdentifiers>"
        "<EncodingConditions><EncodingCondition><ConditionName>default</ConditionName>"
        "<CondtionExpression><lit val=\"1\"/></CondtionExpression></EncodingCondition></EncodingConditions>"
        "<MicrocodeFormat><BitMap>" + _field("ENCODING", 9, 23) + _field("OP", 7, 16) + _field("SIMM16", 16, 0) +
        "</BitMap></MicrocodeFormat></Encoding>"
        "<Encoding Order=\"24\"><EncodingName>SOP1_INST_LITERAL</EncodingName><BitCount>64</BitCount>"
        "<EncodingIdentifierMask Radix=\"2\">"
        "0000000000000000000000000000000011111111100000001111111100000000</EncodingIdentifierMask>"
        "<EncodingIdentifiers><EncodingIdentifier Radix=\"2\">10111110100000000000001100000000</EncodingIdentifier>"
        "</EncodingIdentifiers><EncodingConditions><EncodingCondition><ConditionName>has_lit_0</ConditionName>"
        f"<CondtionExpression>{SOP1_HAS_LIT}</CondtionExpression></EncodingCondition></EncodingConditions>"
        "<MicrocodeFormat><BitMap>" + SOP1_FIELDS + _field("LITERAL", 32, 32) +
        "</BitMap></MicrocodeFormat></Encoding>"
        f"{extra_encoding}</Encodings>"
        "<Instructions>"
        "<Instruction><InstructionFlags><IsBranch>FALSE</IsBranch><IsProgramTerminator>FALSE</IsProgramTerminator>"
        "<IsImmediatelyExecuted>TRUE</IsImmediatelyExecuted></InstructionFlags><InstructionName>S_NOP</InstructionName>"
        "<InstructionEncodings><InstructionEncoding><EncodingName>ENC_SOPP</EncodingName>"
        f"<EncodingCondition>default</EncodingCondition><Opcode Radix=\"10\">{snop_opcode}</Opcode><Operands>"
        + _operand("SIMM16", "OPR_SIMM16", "FMT_NUM_B16", 16, "I") +
        "</Operands></InstructionEncoding></InstructionEncodings>"
        "<FunctionalGroup><Name>WAVE_CONTROL</Name><FunctionalSubgroups><Subgroup>NOT_ASSIGNED</Subgroup>"
        "</FunctionalSubgroups></FunctionalGroup></Instruction>"
        "<Instruction><InstructionFlags><IsProgramTerminator>TRUE</IsProgramTerminator></InstructionFlags>"
        "<InstructionName>S_ENDPGM</InstructionName><InstructionEncodings><InstructionEncoding>"
        "<EncodingName>ENC_SOPP</EncodingName><EncodingCondition>default</EncodingCondition>"
        "<Opcode Radix=\"10\">1</Opcode><Operands/></InstructionEncoding></InstructionEncodings>"
        "<FunctionalGroup><Name>WAVE_CONTROL</Name></FunctionalGroup></Instruction>"
        "<Instruction><InstructionName>S_MOV_B32</InstructionName><InstructionEncodings>"
        "<InstructionEncoding><EncodingName>ENC_SOP1</EncodingName>"
        f"<EncodingCondition>{smov_condition}</EncodingCondition><Opcode Radix=\"10\">3</Opcode><Operands>"
        + _operand("SDST", "OPR_SDST", "FMT_NUM_B32", 32, "O") + _operand("SSRC0", "OPR_SSRC", "FMT_NUM_B32", 32, "I")
        + "</Operands></InstructionEncoding>"
        "<InstructionEncoding><EncodingName>SOP1_INST_LITERAL</EncodingName>"
        "<EncodingCondition>has_lit_0</EncodingCondition><Opcode Radix=\"10\">3</Opcode><Operands>"
        + _operand("SDST", "OPR_SDST", "FMT_NUM_B32", 32, "O") + _operand("LITERAL", "OPR_SSRC", "FMT_NUM_B32", 32, "I")
        + "</Operands></InstructionEncoding></InstructionEncodings>"
        "<FunctionalGroup><Name>SALU</Name></FunctionalGroup></Instruction>"
        "</Instructions>"
        "<DataFormats><DataFormat><DataFormatName>FMT_NUM_B16</DataFormatName></DataFormat>"
        "<DataFormat><DataFormatName>FMT_NUM_B32</DataFormatName></DataFormat></DataFormats>"
        "<OperandTypes>"
        "<OperandType IsPartitioned=\"false\"><OperandTypeName>OPR_SDST</OperandTypeName><OperandPredefinedValues>"
        + "".join(f"<PredefinedValue><Name>s{i}</Name><Value>{i}</Value></PredefinedValue>" for i in range(4))
        + "<PredefinedValue><Name>VCC_LO</Name><Value>106</Value></PredefinedValue>"
        "<PredefinedValue><Name>NULL</Name><Value>125</Value></PredefinedValue></OperandPredefinedValues></OperandType>"
        "<OperandType IsPartitioned=\"false\"><OperandTypeName>OPR_SSRC</OperandTypeName><OperandPredefinedValues>"
        + "".join(f"<PredefinedValue><Name>s{i}</Name><Value>{i}</Value></PredefinedValue>" for i in range(4))
        + "<PredefinedValue><Name>0</Name><Value>128</Value></PredefinedValue>"
        "<PredefinedValue><Name>-1</Name><Value>193</Value></PredefinedValue>"
        "<PredefinedValue><Name>0.5</Name><Value>240</Value></PredefinedValue>"
        "<PredefinedValue><Name>SRC_LITERAL</Name><Value>255</Value></PredefinedValue>"
        "</OperandPredefinedValues></OperandType>"
        "<OperandType IsPartitioned=\"true\"><OperandTypeName>OPR_SIMM16</OperandTypeName></OperandType>"
        "</OperandTypes><FunctionalGroups/></ISA></Spec>\n")


def write_case(tmp: Path, xml_text: str, name: str = "zz_synthetic.xml", pin: bool = True,
               pin_digest: str | None = None) -> tuple[Path, Path]:
    d = tmp / "xml"
    d.mkdir(exist_ok=True)
    p = d / name
    p.write_bytes(xml_text.encode("utf-8"))
    digest = pin_digest or hashlib.sha256(p.read_bytes()).hexdigest()
    lock = {"packages": {"gpuopen/synthetic.zip": {"members": [{"name": name, "sha256": digest}] if pin else []}}}
    lock_path = tmp / "lock.json"
    lock_path.write_text(json.dumps(lock), encoding="utf-8")
    return p, lock_path


def run_gen(xml_dir: Path, lock: Path, out: Path, *extra: str):
    return run_script(TOOL, "--xml-dir", str(xml_dir), "--lock", str(lock), "--isa-header", str(ISA_H),
                      "--out", str(out), *extra)




# ------------------------------------------------------------------------------------------- refusals
@pytest.mark.parametrize("prolog,marker", [
    ("<!DOCTYPE Spec [<!ELEMENT Spec ANY>]>\n", "DOCTYPE"),
    ("<!ENTITY lol \"lol\">\n", "ENTITY"),
    ("<!doctype spec>\n", "DOCTYPE"),
])
def test_refuses_doctype_and_entity_on_raw_bytes(tmp_path, prolog, marker):
    xml, lock = write_case(tmp_path, synthetic_xml(prolog=prolog))  # pinned: the refusal precedes the hash check
    r = run_gen(xml.parent, lock, tmp_path / "out.inc")
    assert r.returncode == 1, r.stdout + r.stderr
    assert f"refused: <!{marker}" in r.stderr
    assert not (tmp_path / "out.inc").exists()


@pytest.mark.parametrize("encoding", ["utf-16", "utf-16-le", "utf-32"])
def test_refuses_utf16_utf32_where_markup_is_invisible_to_the_byte_search(tmp_path, encoding):
    # In UTF-16/32 "<!DOCTYPE" is interleaved with NUL bytes; expat would still read the DTD. Pinned on purpose: the
    # refusal must come from the raw-byte gate, before the hash check and before parsing.
    text = synthetic_xml(prolog="<!DOCTYPE Spec [<!ENTITY lol \"lol\">]>\n")
    d = tmp_path / "xml"
    d.mkdir()
    p = d / "zz_synthetic.xml"
    p.write_bytes(text.encode(encoding))
    lock = {"packages": {"gpuopen/synthetic.zip": {"members": [
        {"name": p.name, "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}]}}}
    (tmp_path / "lock.json").write_text(json.dumps(lock), encoding="utf-8")
    r = run_script(TOOL, "--xml", str(p), "--lock", str(tmp_path / "lock.json"), "--isa-header", str(ISA_H),
                   "--out", str(tmp_path / "out.inc"))
    assert r.returncode == 1, r.stdout + r.stderr
    assert "refused: NUL bytes / UTF-16 or UTF-32" in r.stderr
    assert not (tmp_path / "out.inc").exists()


def test_refuses_header_text_with_line_breaks(tmp_path):
    # <Copyright> goes into a // comment of the generated C++: a line break would turn the rest into code.
    xml, lock = write_case(tmp_path, synthetic_xml().replace(
        "Copyright (c) 2026 Synthetic test data.", "Copyright (c) 2026 Synthetic\n#error injected"))
    r = run_gen(xml.parent, lock, tmp_path / "out.inc")
    assert r.returncode == 1, r.stdout + r.stderr
    assert "<Copyright> contains control characters" in r.stderr
    assert not (tmp_path / "out.inc").exists()


def test_refuses_field_operand_not_encoded(tmp_path):
    # An operand that names a microcode field but is not IsBinaryMicrocodeRequired would be decoded as a fixed value.
    text = synthetic_xml().replace(
        "<Operand Input=\"false\" Output=\"true\" IsImplicit=\"false\" IsBinaryMicrocodeRequired=\"true\" Order=\"1\">"
        "<FieldName>SDST</FieldName>",
        "<Operand Input=\"false\" Output=\"true\" IsImplicit=\"false\" IsBinaryMicrocodeRequired=\"false\" "
        "Order=\"1\"><FieldName>SDST</FieldName>", 1)
    assert "IsBinaryMicrocodeRequired=\"false\"" in text
    xml, lock = write_case(tmp_path, text)
    r = run_gen(xml.parent, lock, tmp_path / "out.inc")
    assert r.returncode == 1, r.stdout + r.stderr
    assert "operand field SDST is not IsBinaryMicrocodeRequired" in r.stderr


def test_hash_mismatch_refused(tmp_path):
    xml, lock = write_case(tmp_path, synthetic_xml(), pin_digest="0" * 64)
    r = run_gen(xml.parent, lock, tmp_path / "out.inc")
    assert r.returncode == 1
    assert "does not match the pinned member hash" in r.stderr


def test_unpinned_refused(tmp_path):
    xml, lock = write_case(tmp_path, synthetic_xml(), pin=False)
    r = run_gen(xml.parent, lock, tmp_path / "out.inc")
    assert r.returncode == 1
    assert "has no pinned member hash" in r.stderr


def test_absent_architecture_exits_3(tmp_path):
    xml, lock = write_case(tmp_path, synthetic_xml(arch="AMD CDNA 9"))
    r = run_gen(xml.parent, lock, tmp_path / "out.inc")
    assert r.returncode == 3
    assert "no XML with <ArchitectureName>AMD RDNA 2</ArchitectureName>" in r.stderr
    r = run_gen(tmp_path / "does_not_exist", lock, tmp_path / "out.inc")
    assert r.returncode == 3


@pytest.mark.parametrize("kwargs,needle", [
    ({"extra_encoding": "<Encoding Order=\"99\"><EncodingName>ENC_NEW</EncodingName></Encoding>"},
     "unknown encoding 'ENC_NEW'"),
    ({"sop1_condition": f"<op type=\"||\">{SOP1_DEFAULT}{SOP1_HAS_LIT}</op>"}, "unsupported condition operator '||'"),
    ({"sop1_condition": f"<op type=\"!=\">{_deref('SOP1', 'NOPE')}<lit val=\"255\"/></op>"},
     "references field 'NOPE'"),
    ({"smov_condition": "has_magic"}, "condition 'has_magic' is not defined by the encoding"),
    ({"sop1_extra_field": _field("BRAND_NEW", 1, 31)}, "field 'BRAND_NEW' is not a vi::gpu_xlat::isa::FieldId"),
    ({"snop_opcode": 5}, "opcode 5 has no identifier"),
])
def test_refuses_what_it_does_not_understand(tmp_path, kwargs, needle):
    xml, lock = write_case(tmp_path, synthetic_xml(**kwargs))
    r = run_gen(xml.parent, lock, tmp_path / "out.inc")
    assert r.returncode == 1, r.stdout + r.stderr
    assert needle in r.stderr


# ------------------------------------------------------------------------------------------- output
def test_golden_and_deterministic(tmp_path):
    xml, lock = write_case(tmp_path, synthetic_xml())
    out1, out2 = tmp_path / "a" / "t.inc", tmp_path / "b" / "t.inc"
    r1 = run_gen(xml.parent, lock, out1)
    r2 = run_gen(xml.parent, lock, out2)
    assert r1.returncode == 0 and r2.returncode == 0, r1.stderr + r2.stderr
    text = out1.read_text(encoding="utf-8")
    assert out1.read_bytes() == out2.read_bytes()
    assert str(tmp_path) not in text and str(REPO) not in text  # no absolute paths in the output
    assert text == GOLDEN


def test_finds_the_file_by_architecture_name(tmp_path):
    # A decoy with another architecture sorts first; the file name itself carries no meaning.
    xml, lock = write_case(tmp_path, synthetic_xml(), name="zz_synthetic.xml")
    (xml.parent / "aa_decoy.xml").write_bytes(synthetic_xml(arch="AMD RDNA 1").encode("utf-8"))
    r = run_gen(xml.parent, lock, tmp_path / "out.inc")
    assert r.returncode == 0, r.stderr
    assert "from zz_synthetic.xml" in r.stdout
    # Two files claiming the same architecture are ambiguous.
    (xml.parent / "ab_twin.xml").write_bytes(synthetic_xml().encode("utf-8"))
    r = run_gen(xml.parent, lock, tmp_path / "out2.inc")
    assert r.returncode == 1
    assert "2 XML files declare" in r.stderr


def test_isa_header_enum_lists():
    fields = gen.read_isa_header_enum(ISA_H, "VI_ISA_FIELD_IDS")
    types = gen.read_isa_header_enum(ISA_H, "VI_ISA_OPERAND_TYPES")
    assert "None" not in fields and "None" not in types
    assert {"SRC0", "LITERAL", "OP", "SADDR", "SBASE"} <= set(fields)
    assert {"OPR_SRC", "OPR_VGPR", "OPR_LABEL", "OPR_WAITCNT"} <= set(types)
    assert len(fields) == len(set(fields)) and len(types) == len(set(types))


def test_reviewed_tables_carry_reasons():
    for (enc, cond), (target, reason) in gen.CONDITION_ALIASES.items():
        assert enc in gen.ENCODING_CLASSES and target and len(reason) > 40
    for key, reason in gen.PREDEFINED_SKIPS.items():
        assert len(key) == 2 and len(reason) > 40


@pytest.mark.skipif(not any(REAL_XML_DIR.glob("*.xml")), reason="AMD ISA XML not fetched (OA-3)")
def test_real_rdna2_xml_generates(tmp_path):
    out = tmp_path / "rdna2_isa_tables.inc"
    r = run_script(TOOL, "--xml-dir", str(REAL_XML_DIR), "--lock", str(REAL_LOCK), "--isa-header", str(ISA_H),
                   "--out", str(out))
    assert r.returncode == 0, r.stderr
    text = out.read_text(encoding="utf-8")
    lock = json.loads(REAL_LOCK.read_text(encoding="utf-8"))
    pinned = {m["name"]: m["sha256"] for m in gen._iter_members(lock)}
    assert f"// Source sha256:   {pinned['amdgpu_isa_rdna2.xml']}" in text
    assert "// Architecture:    AMD RDNA 2" in text
    assert "Advanced Micro Devices" in text and "Permission is hereby granted" in text
    assert "constexpr Tables kTables{" in text


GOLDEN = r'''// rdna2_isa_tables.inc -- GENERATED by tools/gen_rdna2_tables.py (generator version 1). Do not edit. Do not commit:
// the tables are derived from AMD's ISA XML and stay in the build tree until the owner confirms the
// licence (docs/PHASE1_DESIGN.md, b2_decoder (1)).
//
// Source file:     zz_synthetic.xml
// Source sha256:   68a04ad1b217fee5a23c66f9f48ecc0e82fe723e0ed56b0eb23cf707671c475d
// Architecture:    AMD RDNA 2
// Schema version:  1.1.1   Release date: 2026-01-01
// Sensitivity:     Test.
// <License>:       MIT
//
// Copyright (c) 2026 Synthetic test data.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"),
// to deal in the Software without restriction, including without limitation
// the rights to use, copy, modify, merge, publish, distribute, sublicense,
// and/or sell copies of the Software, and to permit persons to whom
// the Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included
// in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
// OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
// THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
// OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
// ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
// OR OTHER DEALINGS IN THE SOFTWARE.
//
// Statistics: encodings 3, instructions 3, instruction_encodings 4, operand_types 3

namespace vi::gpu_xlat::isa::generated {

constexpr Field kFields[] = {
    {FieldId::ENCODING, 1, {{23, 9}, {0, 0}}, 0, 0},
    {FieldId::OP, 1, {{8, 8}, {0, 0}}, 0, 0},
    {FieldId::SDST, 1, {{16, 7}, {0, 0}}, 0, 0},
    {FieldId::SSRC0, 1, {{0, 8}, {0, 0}}, 0, 0},
    {FieldId::ENCODING, 1, {{23, 9}, {0, 0}}, 0, 0},
    {FieldId::OP, 1, {{16, 7}, {0, 0}}, 0, 0},
    {FieldId::SIMM16, 1, {{0, 16}, {0, 0}}, 0, 0},
    {FieldId::ENCODING, 1, {{23, 9}, {0, 0}}, 0, 0},
    {FieldId::OP, 1, {{8, 8}, {0, 0}}, 0, 0},
    {FieldId::SDST, 1, {{16, 7}, {0, 0}}, 0, 0},
    {FieldId::SSRC0, 1, {{0, 8}, {0, 0}}, 0, 0},
    {FieldId::LITERAL, 1, {{32, 32}, {0, 0}}, 0, 0},
};

constexpr CondClause kClauses[] = {
    {FieldId::SSRC0, CondOp::Ne, 1, {255, 0, 0, 0, 0, 0}},
    {FieldId::SSRC0, CondOp::Eq, 1, {255, 0, 0, 0, 0, 0}},
};

constexpr Condition kConditions[] = {
    {"default", 0, 1},
    {"default", 1, 0},
    {"has_lit_0", 1, 1},
};

constexpr uint32_t kIdentifiers[] = {
    0xbe800300u,
    0xbf800000u,
    0xbf810000u,
    0xbe800300u,
};

constexpr Encoding kEncodings[] = {
    {"ENC_SOP1", Family::SOP1, Variant::Base, false, -1, 32, 0xff80ff00u, 0, 1, 0, 4, 0, 1, 0, 1},
    {"ENC_SOPP", Family::SOPP, Variant::Base, false, 1, 32, 0xffff0000u, 1, 2, 4, 3, 1, 1, 1, 2},
    {"SOP1_INST_LITERAL", Family::SOP1, Variant::Literal, false, 24, 64, 0xff80ff00u, 3, 1, 7, 5, 2, 1, 3, 1},
};

constexpr InstructionInfo kInstructions[] = {
    {"S_NOP", static_cast<uint16_t>(inst_flag::ImmediatelyExecuted), "WAVE_CONTROL", "NOT_ASSIGNED"},
    {"S_ENDPGM", static_cast<uint16_t>(inst_flag::ProgramTerminator), "WAVE_CONTROL", ""},
    {"S_MOV_B32", static_cast<uint16_t>(0), "SALU", ""},
};

constexpr OperandSpec kOperands[] = {
    {FieldId::SDST, OperandTypeId::OPR_SDST, 0x0au, 32, 1},
    {FieldId::SSRC0, OperandTypeId::OPR_SSRC, 0x09u, 32, 1},
    {FieldId::SIMM16, OperandTypeId::OPR_SIMM16, 0x09u, 16, 0},
    {FieldId::SDST, OperandTypeId::OPR_SDST, 0x0au, 32, 1},
    {FieldId::LITERAL, OperandTypeId::OPR_SSRC, 0x09u, 32, 1},
};

constexpr InstEncoding kInstEncodings[] = {
    {2, 0, 3, 0, 0, 2},
    {0, 1, 0, 1, 2, 1},
    {1, 1, 1, 1, 3, 0},
    {2, 2, 3, 2, 3, 2},
};

constexpr const char* kDataFormats[] = {
    "FMT_NUM_B16",
    "FMT_NUM_B32",
};

constexpr PredefRun kPredefined[] = {
    {0, 4, ValueKind::Sgpr, 0, "s0"},
    {106, 1, ValueKind::Special, 0, "VCC_LO"},
    {125, 1, ValueKind::Special, 0, "NULL"},
    {0, 4, ValueKind::Sgpr, 0, "s0"},
    {128, 1, ValueKind::InlineInt, 0, "0"},
    {193, 1, ValueKind::InlineInt, -1, "-1"},
    {240, 1, ValueKind::InlineFloat, static_cast<int32_t>(0x3f000000u), "0.5"},
    {255, 1, ValueKind::LiteralMarker, 0, "SRC_LITERAL"},
};

constexpr OperandTypeInfo kOperandTypes[] = {
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {"OPR_SDST", 0, 3, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {"OPR_SIMM16", 3, 0, true},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {"OPR_SSRC", 3, 5, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
    {nullptr, 0, 0, false},
};

static_assert(std::size(kOperandTypes) == kOperandTypeCount);

constexpr Tables kTables{
    "AMD RDNA 2",  // architecture
    "zz_synthetic.xml",  // source_file
    "68a04ad1b217fee5a23c66f9f48ecc0e82fe723e0ed56b0eb23cf707671c475d",  // source_sha256
    "Copyright (c) 2026 Synthetic test data.",  // copyright
    "MIT",  // license
    "Test.",  // sensitivity
    "1.1.1",  // schema_version
    "2026-01-01",  // release_date
    std::span{kEncodings},
    std::span{kIdentifiers},
    std::span{kFields},
    std::span{kClauses},
    std::span{kConditions},
    std::span{kInstructions},
    std::span{kInstEncodings},
    std::span{kOperands},
    std::span{kDataFormats},
    std::span{kPredefined},
    std::span{kOperandTypes},
};

}  // namespace vi::gpu_xlat::isa::generated
'''
