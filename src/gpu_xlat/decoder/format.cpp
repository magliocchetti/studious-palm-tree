// llvm-objdump-like text for decoded RDNA2 instructions (gfx1030 syntax, AMD XML mnemonics).
//
// Verified against llvm-objdump-18 on the committed gfx1030 corpus (tests/gpu_corpus/out/*.s, checked by
// test_decoder_corpus): SOP1/SOP2/SOPC/SOPP (s_waitcnt, branches, s_clause, s_nop), SMEM loads, VOP1/VOP2/VOPC
// (e32, literals, implicit vcc), VOP3/VOP3B (abs, sdst, null), VOP1 SDWA, DS (offset), GLOBAL (off/saddr,
// offset, atomics without return). Everything else below is marked "(unverified against llvm-objdump)": it
// follows the RDNA2 ISA guide's field meanings but no corpus instruction exercises LLVM's exact spelling.
#include <cstdio>
#include <string>
#include <string_view>

#include "vi/gpu_xlat/decoder.h"

namespace vi::gpu_xlat {
namespace {

using namespace isa;

constexpr uint16_t kSgprNull = 125;  // RDNA2 ISA guide §13 scalar operand table: "125 NULL"

std::string lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

std::string fmt(const char* f, auto... args) {
  char buf[96];
  std::snprintf(buf, sizeof buf, f, args...);
  return buf;
}

std::string reg_text(char prefix, unsigned first, unsigned dwords) {
  if (dwords <= 1) return fmt("%c%u", prefix, first);
  return fmt("%c[%u:%u]", prefix, first, first + dwords - 1);
}

std::string special_text(const Operand& o) {
  std::string n = lower(o.name != nullptr ? o.name : "?");
  if (o.dwords >= 2) {
    if (n.size() > 4 && n.compare(0, 4, "ttmp") == 0) {
      unsigned first = 0;
      for (size_t i = 4; i < n.size() && n[i] >= '0' && n[i] <= '9'; ++i) first = first * 10 + unsigned(n[i] - '0');
      return fmt("ttmp[%u:%u]", first, first + o.dwords - 1u);
    }
    if (n.size() > 3 && n.compare(n.size() - 3, 3, "_lo") == 0) n.resize(n.size() - 3);  // vcc_lo -> vcc
  }
  return n;
}

// LLVM AMDGPUInstPrinter prints a 32-bit immediate by VALUE: integers in [-16, 64] in decimal, the inline float
// constants by name, anything else as hex. The corpus verifies the hex and decimal paths.
std::string literal_text(uint32_t v, bool half) {
  const int32_t s = static_cast<int32_t>(v);
  if (s >= -16 && s <= 64) return std::to_string(s);
  struct Named {
    uint32_t bits;
    const char* text;
  };
  // f32 bit patterns of the inline float constants (RDNA2 ISA guide §13 SRC0 table values 240..248).
  static constexpr Named kF32[] = {{0x3f000000u, "0.5"}, {0xbf000000u, "-0.5"}, {0x3f800000u, "1.0"},
                                   {0xbf800000u, "-1.0"}, {0x40000000u, "2.0"}, {0xc0000000u, "-2.0"},
                                   {0x40800000u, "4.0"}, {0xc0800000u, "-4.0"}, {0x3e22f983u, "0.15915494"}};
  // f16 patterns: (unverified against llvm-objdump) - no corpus instruction has a 16-bit literal.
  static constexpr Named kF16[] = {{0x3800u, "0.5"}, {0xb800u, "-0.5"}, {0x3c00u, "1.0"}, {0xbc00u, "-1.0"},
                                   {0x4000u, "2.0"}, {0xc000u, "-2.0"}, {0x4400u, "4.0"}, {0xc400u, "-4.0"},
                                   {0x3118u, "0.15915494"}};
  for (const Named& n : half ? std::span<const Named>(kF16) : std::span<const Named>(kF32)) {
    if (n.bits == v) return n.text;
  }
  return fmt("0x%x", v);
}

// s_waitcnt SIMM16: vmcnt = {SIMM16[15:14], SIMM16[3:0]}, expcnt = SIMM16[6:4], lgkmcnt = SIMM16[13:8]
// (RDNA2 ISA guide §12 SOPP S_WAITCNT). Counters at their maximum are omitted unless all are (LLVM style).
std::string waitcnt_text(uint32_t v) {
  const unsigned vm = (v & 0xFu) | (((v >> 14) & 0x3u) << 4);
  const unsigned exp = (v >> 4) & 0x7u;
  const unsigned lgkm = (v >> 8) & 0x3Fu;
  const bool all_default = vm == 63 && exp == 7 && lgkm == 63;
  std::string out;
  auto add = [&](const char* name, unsigned value, bool is_default) {
    if (is_default && !all_default) return;
    if (!out.empty()) out += ' ';
    out += fmt("%s(%u)", name, value);
  };
  add("vmcnt", vm, vm == 63);
  add("expcnt", exp, exp == 7);
  add("lgkmcnt", lgkm, lgkm == 63);
  return out;
}

std::string imm_text(const Instruction& inst, const Operand& o) {
  const uint32_t v = static_cast<uint32_t>(o.imm);
  switch (o.type) {
    case OperandTypeId::OPR_WAITCNT: return waitcnt_text(v);
    case OperandTypeId::OPR_SIMM16:
      // SOPP immediates (s_nop, s_sleep, s_setprio, ...) print in decimal (corpus: "s_nop 0"); SOPK immediates
      // in hex (unverified against llvm-objdump).
      return inst.family == Family::SOPP ? std::to_string(v & 0xFFFFu) : fmt("0x%x", v & 0xFFFFu);
    default:
      // s_clause (corpus: "s_clause 0x1"); hwreg / sendmsg / depctr / version print raw in hex where LLVM uses a
      // symbolic form (unverified against llvm-objdump).
      return fmt("0x%x", v);
  }
}

// A 16-bit floating-point operand (XML data format FMT_NUM_F16 / FMT_NUM_PK2_F16 with a 16-bit size).
bool is_half(const Operand& o) {
  const isa::Tables* t = isa::rdna2_tables();
  if (t == nullptr || o.size_bits != 16 || o.format >= t->data_formats.size()) return false;
  return std::string_view(t->data_formats[o.format]).find("F16") != std::string_view::npos;
}

std::string operand_text(const Instruction& inst, const Operand& o) {
  std::string core;
  switch (o.kind) {
    case OperandKind::Sgpr: core = reg_text('s', o.index, o.dwords); break;
    case OperandKind::Vgpr: core = reg_text('v', o.index, o.dwords); break;
    case OperandKind::Special:
      if ((inst.family == Family::GLOBAL || inst.family == Family::SCRATCH) && o.field == FieldId::SADDR &&
          o.index == kSgprNull) {
        core = "off";
      } else {
        core = special_text(o);
      }
      break;
    case OperandKind::InlineConst: core = o.name != nullptr ? o.name : std::to_string(o.imm); break;
    case OperandKind::Literal: core = literal_text(static_cast<uint32_t>(o.imm), is_half(o)); break;
    case OperandKind::Imm: core = imm_text(inst, o); break;
    case OperandKind::Label: core = std::to_string(static_cast<uint64_t>(o.imm) & 0xFFFFu); break;  // raw simm16
  }
  if (o.mods & opmod::Sext) core = "sext(" + core + ")";
  if (o.mods & opmod::Abs) core = "|" + core + "|";
  if (o.mods & opmod::Neg) core = "-" + core;
  return core;
}

bool visible(const Instruction& inst, const Operand& o) {
  if (o.implicit) return false;
  // v_cmpx_* write EXEC; LLVM's gfx10 syntax names no destination for them (corpus: "v_cmpx_ne_u32_e32 0, v3",
  // "v_cmpx_gt_u32_e64 s8, v1").
  if (o.type == OperandTypeId::OPR_EXEC && o.output) return false;
  // FLAT (segment 0) has no saddr operand in LLVM syntax (unverified against llvm-objdump).
  if (inst.family == Family::FLAT && o.field == FieldId::SADDR) return false;
  return true;
}

std::string bits_list(uint64_t bits, unsigned n) {
  std::string s = "[";
  for (unsigned i = 0; i < n; ++i) {
    if (i) s += ',';
    s += ((bits >> i) & 1u) ? '1' : '0';
  }
  return s + "]";
}

const char* sdwa_sel(uint64_t v) {
  // RDNA2 ISA guide Table 88 (DST_SEL / SRCn_SEL): 0..3 bytes, 4..5 words, 6 dword.
  static constexpr const char* kSel[] = {"BYTE_0", "BYTE_1", "BYTE_2", "BYTE_3", "WORD_0", "WORD_1", "DWORD"};
  return v < 7 ? kSel[v] : "INVALID";
}

const char* sdwa_unused(uint64_t v) {
  // RDNA2 ISA guide Table 88 (DST_U): 0 pad with zeros, 1 sign extend, 2 preserve.
  static constexpr const char* kUnused[] = {"UNUSED_PAD", "UNUSED_SEXT", "UNUSED_PRESERVE"};
  return v < 3 ? kUnused[v] : "INVALID";
}

std::string omod_text(uint64_t v) {
  // VOP3 OMOD: "0=none, 1=*2, 2=*4, 3=div-2" (RDNA2 ISA guide §13 VOP3 fields).
  switch (v) {
    case 1: return " mul:2";
    case 2: return " mul:4";
    case 3: return " div:2";
    default: return "";
  }
}

bool is_two_address_ds(std::string_view upper_name) {
  // "Instructions with two addresses (for example: READ2) use the offsets separately" (ISA guide Table 54).
  for (std::string_view p : {"DS_READ2", "DS_WRITE2", "DS_WRXCHG2"}) {
    if (upper_name.substr(0, p.size()) == p) return true;
  }
  return false;
}

std::string modifiers(const Instruction& inst) {
  auto f = [&](FieldId id) { return field_value(inst, id).value_or(0); };
  auto has = [&](FieldId id) { return field_value(inst, id).has_value(); };
  std::string m;
  auto flag = [&](FieldId id, const char* text) {
    if (f(id)) m += text;
  };
  switch (inst.family) {
    case Family::SMEM:
      flag(FieldId::GLC, " glc");
      flag(FieldId::DLC, " dlc");
      break;
    case Family::DS: {
      const uint64_t o0 = f(FieldId::OFFSET0), o1 = f(FieldId::OFFSET1);
      if (is_two_address_ds(inst.name)) {  // (unverified against llvm-objdump)
        if (o0) m += fmt(" offset0:%llu", static_cast<unsigned long long>(o0));
        if (o1) m += fmt(" offset1:%llu", static_cast<unsigned long long>(o1));
      } else if (const uint64_t off = (o1 << 8) | o0; off != 0) {
        m += fmt(" offset:%llu", static_cast<unsigned long long>(off));
      }
      flag(FieldId::GDS, " gds");
      break;
    }
    case Family::FLAT:
    case Family::GLOBAL:
    case Family::SCRATCH: {
      // OFFSET: "Scratch, Global: 12-bit signed byte offset. Flat: must be positive" / "11-bit unsigned offset
      // (MSB is ignored)" (ISA guide §9.1 and §13 FLAT fields).
      const uint64_t raw = f(FieldId::OFFSET);
      const int64_t off = inst.family == Family::FLAT ? static_cast<int64_t>(raw & 0x7FFu)
                                                      : static_cast<int64_t>((raw ^ 0x800u) & 0xFFFu) - 0x800;
      if (off != 0) m += fmt(" offset:%lld", static_cast<long long>(off));
      flag(FieldId::GLC, " glc");
      flag(FieldId::SLC, " slc");
      flag(FieldId::DLC, " dlc");
      flag(FieldId::LDS, " lds");  // (unverified against llvm-objdump)
      break;
    }
    case Family::VOP3: {
      if (const uint64_t os = f(FieldId::OP_SEL); os != 0) m += " op_sel:" + bits_list(os, 4);  // (unverified)
      flag(FieldId::CLAMP, " clamp");
      m += omod_text(f(FieldId::OMOD));
      break;
    }
    case Family::VOP3P: {  // (unverified against llvm-objdump)
      unsigned nsrc = 0;
      for (size_t i = 0; i < inst.nops; ++i) nsrc += inst.ops[i].input && inst.ops[i].encoded && !inst.ops[i].implicit;
      const uint64_t hi = f(FieldId::OP_SEL_HI) | (f(FieldId::OP_SEL_HI_2) << 2);
      if (const uint64_t os = f(FieldId::OP_SEL); os != 0) m += " op_sel:" + bits_list(os, nsrc);
      if ((hi & ((1u << nsrc) - 1)) != ((1u << nsrc) - 1)) m += " op_sel_hi:" + bits_list(hi, nsrc);
      if (const uint64_t n = f(FieldId::NEG); n != 0) m += " neg_lo:" + bits_list(n, nsrc);
      if (const uint64_t n = f(FieldId::NEG_HI); n != 0) m += " neg_hi:" + bits_list(n, nsrc);
      flag(FieldId::CLAMP, " clamp");
      break;
    }
    case Family::MUBUF:
    case Family::MTBUF: {  // (unverified against llvm-objdump)
      flag(FieldId::OFFEN, " offen");
      flag(FieldId::IDXEN, " idxen");
      if (inst.family == Family::MTBUF) m += fmt(" format:%llu", static_cast<unsigned long long>(f(FieldId::FORMAT)));
      if (const uint64_t off = f(FieldId::OFFSET); off != 0) m += fmt(" offset:%llu", static_cast<unsigned long long>(off));
      flag(FieldId::GLC, " glc");
      flag(FieldId::SLC, " slc");
      flag(FieldId::DLC, " dlc");
      flag(FieldId::LDS, " lds");
      flag(FieldId::TFE, " tfe");
      break;
    }
    case Family::MIMG: {  // (unverified against llvm-objdump)
      m += fmt(" dmask:0x%llx", static_cast<unsigned long long>(f(FieldId::DMASK)));
      m += fmt(" dim:%llu", static_cast<unsigned long long>(f(FieldId::DIM)));
      flag(FieldId::UNORM, " unorm");
      flag(FieldId::DLC, " dlc");
      flag(FieldId::GLC, " glc");
      flag(FieldId::SLC, " slc");
      flag(FieldId::R128, " r128");
      flag(FieldId::A16, " a16");
      flag(FieldId::TFE, " tfe");
      flag(FieldId::LWE, " lwe");
      flag(FieldId::D16, " d16");
      break;
    }
    case Family::EXP:  // (unverified against llvm-objdump)
      flag(FieldId::DONE, " done");
      flag(FieldId::COMPR, " compr");
      flag(FieldId::VM, " vm");
      break;
    default: break;
  }
  if (inst.variant == Variant::Sdwa) {
    // LLVM order: clamp, omod, then the selects (VOPC has no dst_sel / dst_unused).
    flag(FieldId::CLAMP, " clamp");
    m += omod_text(f(FieldId::OMOD));
    if (has(FieldId::DST_SEL)) m += std::string(" dst_sel:") + sdwa_sel(f(FieldId::DST_SEL));
    if (has(FieldId::DST_UNUSED)) m += std::string(" dst_unused:") + sdwa_unused(f(FieldId::DST_UNUSED));
    m += std::string(" src0_sel:") + sdwa_sel(f(FieldId::SRC0_SEL));
    if (inst.family != Family::VOP1) m += std::string(" src1_sel:") + sdwa_sel(f(FieldId::SRC1_SEL));
  } else if (inst.variant == Variant::Dpp16) {  // (unverified against llvm-objdump)
    const uint64_t c = f(FieldId::DPP_CTRL);
    if (c <= 0xFF) {
      m += fmt(" quad_perm:[%u,%u,%u,%u]", unsigned(c & 3), unsigned((c >> 2) & 3), unsigned((c >> 4) & 3),
               unsigned((c >> 6) & 3));
    } else if (c >= 0x101 && c <= 0x10F) {
      m += fmt(" row_shl:%u", unsigned(c & 0xF));
    } else if (c >= 0x111 && c <= 0x11F) {
      m += fmt(" row_shr:%u", unsigned(c & 0xF));
    } else if (c >= 0x121 && c <= 0x12F) {
      m += fmt(" row_ror:%u", unsigned(c & 0xF));
    } else if (c == 0x140) {
      m += " row_mirror";
    } else if (c == 0x141) {
      m += " row_half_mirror";
    } else {
      m += fmt(" dpp_ctrl:0x%x", unsigned(c));
    }
    m += fmt(" row_mask:0x%x bank_mask:0x%x", unsigned(f(FieldId::ROW_MASK)), unsigned(f(FieldId::BANK_MASK)));
    flag(FieldId::BOUND_CTRL, " bound_ctrl:1");
    flag(FieldId::FI, " fi:1");
  } else if (inst.variant == Variant::Dpp8) {  // (unverified against llvm-objdump)
    m += " dpp8:[";
    const FieldId lanes[] = {FieldId::LANE_SEL_0, FieldId::LANE_SEL_1, FieldId::LANE_SEL_2, FieldId::LANE_SEL_3,
                             FieldId::LANE_SEL_4, FieldId::LANE_SEL_5, FieldId::LANE_SEL_6, FieldId::LANE_SEL_7};
    for (size_t i = 0; i < 8; ++i) m += fmt(i ? ",%u" : "%u", unsigned(f(lanes[i])));
    m += "]";
    if (f(FieldId::SRC0) == 234) m += " fi:1";  // the XML's has_dpp8 condition: SRC0 in {233, 234}
  }
  return m;
}

// SMEM OFFSET is "a 21-bit SIGNED BYTE offset" (AMD RDNA2 XML, ENC_SMEM <Field> OFFSET <Description>): printed in
// hex with a leading '-' when negative, the way LLVM's MCInstPrinter::formatHex prints a negative immediate
// (negative offsets: unverified against llvm-objdump - the corpus has none).
std::string smem_imm_text(int64_t off) {
  return off < 0 ? fmt("-0x%llx", static_cast<unsigned long long>(-off)) : fmt("0x%llx", static_cast<unsigned long long>(off));
}

// SMEM's SOFFSET operand: LLVM prints the immediate OFFSET when SOFFSET is NULL ("0x18"), "null" when both are
// zero/NULL (both verified on the corpus), and the SGPR plus " offset:" otherwise (unverified).
std::string smem_offset_text(const Instruction& inst, const Operand& o, std::string& extra) {
  const uint64_t raw = field_value(inst, FieldId::OFFSET).value_or(0) & 0x1FFFFFu;
  const int64_t off = static_cast<int64_t>(raw ^ 0x100000u) - 0x100000;  // sign-extend 21 bits
  if (o.kind == OperandKind::Special && o.index == kSgprNull) return off != 0 ? smem_imm_text(off) : "null";
  if (off != 0) extra += " offset:" + smem_imm_text(off);
  return operand_text(inst, o);
}

}  // namespace

std::string format(const Instruction& inst, const DecodeOptions& options) {
  (void)options;
  std::string out = lower(inst.name);
  std::string extra;
  bool first = true;
  for (size_t i = 0; i < inst.nops; ++i) {
    const Operand& o = inst.ops[i];
    if (!visible(inst, o)) continue;
    std::string text;
    if (inst.family == Family::SMEM && o.field == FieldId::SOFFSET) {
      text = smem_offset_text(inst, o, extra);
    } else if (inst.family == Family::VINTRP && o.field == FieldId::ATTR) {  // (unverified against llvm-objdump)
      static constexpr char kChan[] = {'x', 'y', 'z', 'w'};
      text = operand_text(inst, o) + "." + kChan[field_value(inst, FieldId::ATTRCHAN).value_or(0) & 3u];
    } else {
      text = operand_text(inst, o);
    }
    out += first ? " " : ", ";
    out += text;
    first = false;
  }
  return out + extra + modifiers(inst);
}

}  // namespace vi::gpu_xlat
