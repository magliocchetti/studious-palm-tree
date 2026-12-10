// Table-driven RDNA2 decoder (see vi/gpu_xlat/decoder.h for the contract).
//
// Algorithm (XML schema: third_party/GPUOpen-Tools__isa_spec_manager/documentation/spec_documentation.md):
//   1. Encodings are tried in XML Order. An encoding is a candidate when (dword0 & match_mask) is one of its
//      identifiers (identifier = encoding bits + opcode bits; match_mask adds the OP bits the XML's identifier
//      mask leaves out, e.g. MUBUF OP[7] at bit 25 and MIMG OP[7] at bit 0).
//   2. The candidate's instruction encodings with that opcode are checked in table order; the first whose
//      encoding condition holds (e.g. VOP2 'default' = SRC0 not in {DPP16, DPP8, DPP8FI, literal, SDWA}, or
//      VOP2_INST_LITERAL 'has_lit' = SRC0 == 255) decodes the instruction. If none holds, the search continues
//      with the next encoding in Order, which is how literal / SDWA / DPP variants are reached.
//   3. Operands follow the XML operand list; register numbers, special registers and inline constants come from
//      the operand type's predefined values.
#include <algorithm>
#include <cstdio>
#include <new>
#include <string>
#include <utility>

#include "vi/gpu_xlat/decoder.h"

namespace vi::gpu_xlat {
namespace {

using namespace isa;

// Scalar operand codes from the RDNA2 ISA guide (docs/vendor/amd_rdna2_isa.pdf, §13 VOP3 SRC0 table:
// "125 NULL", "127 EXEC_HI") and §9.1 FLAT SADDR: "To disable use, set this field to NULL or 0x7f".
constexpr uint32_t kSgprNull = 125;
constexpr uint32_t kSaddrDisabledAlt = 0x7F;

std::unexpected<DecodeError> fail(uint64_t pc, std::string message) {
  return std::unexpected(DecodeError{std::move(message), pc});
}

std::string hex32(uint32_t v) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "0x%08x", v);
  return buf;
}

int64_t sign_extend(uint64_t v, unsigned bits) {
  const uint64_t m = uint64_t{1} << (bits - 1);
  v &= (uint64_t{1} << bits) - 1;
  return static_cast<int64_t>((v ^ m) - m);
}

struct Ctx {
  const Tables& t;
  const Encoding& e;
  std::span<const uint32_t> words;
  const DecodeOptions& opt;
  uint64_t pc;

  std::optional<uint64_t> fv(FieldId id) const {
    const Field* f = find_field(t, e, id);
    if (f == nullptr) return std::nullopt;
    return extract(*f, words);
  }
};

// Fills kind / index / imm / name from the operand type's predefined values. False if undefined.
bool resolve_value(const Tables& t, OperandTypeId type, uint32_t value, Operand& o) {
  const size_t ti = static_cast<size_t>(type);
  if (ti >= t.operand_types.size() || t.operand_types[ti].name == nullptr) return false;
  const OperandTypeInfo& info = t.operand_types[ti];
  if (info.nruns == 0) {  // partitioned immediates (waitcnt, hwreg, simm16, ...) and value-free types
    o.kind = OperandKind::Imm;
    o.imm = value;
    return true;
  }
  const PredefRun* r = find_value(t, type, value);
  if (r == nullptr) return false;
  switch (r->kind) {
    case ValueKind::Sgpr:
      o.kind = OperandKind::Sgpr;
      o.index = static_cast<uint16_t>(r->base + static_cast<int32_t>(value - r->value));
      return true;
    case ValueKind::Vgpr:
      o.kind = OperandKind::Vgpr;
      o.index = static_cast<uint16_t>(r->base + static_cast<int32_t>(value - r->value));
      return true;
    case ValueKind::Special:
      o.kind = OperandKind::Special;
      o.index = static_cast<uint16_t>(value);
      o.name = r->name;
      // OPR_VCC / OPR_EXEC name their single value "vcc" / "exec" (the 64-bit pair) although the operand is one
      // lane mask whose width depends on the wave size: use the scalar-source name of the same code instead
      // ("VCC_LO" / "EXEC_LO"); format() prints the pair name when the operand spans two dwords.
      if (type == OperandTypeId::OPR_VCC || type == OperandTypeId::OPR_EXEC) {
        const PredefRun* canon = find_value(t, OperandTypeId::OPR_SRC, value);
        if (canon != nullptr && canon->kind == ValueKind::Special) o.name = canon->name;
      }
      return true;
    case ValueKind::InlineInt:
      o.kind = OperandKind::InlineConst;
      o.index = static_cast<uint16_t>(value);
      o.imm = r->base;
      o.name = r->name;
      return true;
    case ValueKind::InlineFloat:
      o.kind = OperandKind::InlineConst;
      o.index = static_cast<uint16_t>(value);
      o.imm = static_cast<uint32_t>(r->base);
      o.float_const = true;
      o.name = r->name;
      return true;
    case ValueKind::LiteralMarker:
      return false;  // the literal code outside a *_INST_LITERAL variant: no literal dword was selected
  }
  return false;
}

uint32_t single_value_of(const Tables& t, OperandTypeId type) {
  const size_t ti = static_cast<size_t>(type);
  if (ti >= t.operand_types.size()) return 0;
  const OperandTypeInfo& info = t.operand_types[ti];
  if (info.name == nullptr || info.nruns == 0 || size_t{info.first_run} >= t.predefined.size()) return 0;
  return t.predefined[info.first_run].value;
}

bool is_source_field(FieldId f) {
  return f == FieldId::SRC0 || f == FieldId::SRC1 || f == FieldId::SRC2 || f == FieldId::LITERAL ||
         f == FieldId::VSRC0 || f == FieldId::VSRC1;
}

// Modifier slot of a source operand: SRCn / VSRCn -> n (the NEG / ABS bit index), a LITERAL takes the slot of the
// source it replaces, i.e. the number of source operands listed before it (VOP3_INST_LITERAL keeps the order).
unsigned source_slot(FieldId f, unsigned sources_before) {
  switch (f) {
    case FieldId::SRC0: case FieldId::VSRC0: return 0;
    case FieldId::SRC1: case FieldId::VSRC1: return 1;
    case FieldId::SRC2: return 2;
    default: return sources_before;
  }
}

void apply_source_mods(const Ctx& c, unsigned slot, Operand& o) {
  const Encoding& e = c.e;
  auto bit = [&](FieldId id, unsigned b) {
    const auto v = c.fv(id);
    return v && ((*v >> b) & 1u) != 0;
  };
  if (e.family == Family::VOP3) {
    // VOP3 NEG[61+i] / ABS[8+i] apply to source i (ISA guide §13 VOP3: "[63:61] Negate input").
    if (bit(FieldId::NEG, slot)) o.mods |= opmod::Neg;
    if (bit(FieldId::ABS, slot)) o.mods |= opmod::Abs;
    return;
  }
  if (e.variant == Variant::Sdwa || e.variant == Variant::Dpp16) {
    // SDWA / DPP16 second dword: SRCn_NEG, SRCn_ABS (and SRCn_SEXT for SDWA), ISA guide Tables 88-90.
    const bool s1 = slot == 1;
    if (bit(s1 ? FieldId::SRC1_NEG : FieldId::SRC0_NEG, 0)) o.mods |= opmod::Neg;
    if (bit(s1 ? FieldId::SRC1_ABS : FieldId::SRC0_ABS, 0)) o.mods |= opmod::Abs;
    if (e.variant == Variant::Sdwa && bit(s1 ? FieldId::SRC1_SEXT : FieldId::SRC0_SEXT, 0)) o.mods |= opmod::Sext;
  }
}

std::expected<Instruction, DecodeError> build(const Ctx& c, const InstEncoding& ie, size_t enc_index) {
  const Tables& t = c.t;
  const Encoding& e = c.e;
  if (ie.instruction >= t.instructions.size() || size_t{ie.first_operand} + ie.noperands > t.operands.size() ||
      ie.noperands > kMaxOperands) {
    return fail(c.pc, "ISA table inconsistency (instruction encoding out of range)");
  }
  const isa::InstructionInfo& def = t.instructions[ie.instruction];
  Instruction inst;
  inst.pc = c.pc;
  inst.size = static_cast<uint8_t>(e.bits / 8);
  inst.encoding = static_cast<uint16_t>(enc_index);
  inst.family = e.family;
  inst.variant = e.variant;
  inst.opcode = ie.opcode;
  inst.op_id = ie.instruction;
  inst.name = def.name;
  inst.flags = def.flags;
  for (size_t i = 0; i < c.words.size() && i < inst.words.size(); ++i) inst.words[i] = c.words[i];
  if (find_field(t, e, FieldId::LITERAL) != nullptr) inst.flags |= decoded_flag::HasLiteral;

  unsigned sources_seen = 0;
  for (size_t k = 0; k < ie.noperands; ++k) {
    const OperandSpec& s = t.operands[ie.first_operand + k];
    Operand o;
    o.type = s.type;
    o.field = s.field;
    o.size_bits = s.size_bits;
    o.format = s.format;
    o.input = (s.flags & operand_flag::Input) != 0;
    o.output = (s.flags & operand_flag::Output) != 0;
    o.implicit = (s.flags & operand_flag::Implicit) != 0;
    o.encoded = (s.flags & operand_flag::Encoded) != 0;
    const unsigned dwords = (s.flags & operand_flag::LaneMask) != 0 ? (c.opt.wave32 ? 1u : 2u)
                                                                     : std::max(1u, (s.size_bits + 31u) / 32u);
    o.dwords = static_cast<uint8_t>(std::min(dwords, 255u));

    if (o.implicit || !o.encoded || s.field == FieldId::None) {
      // Not in the machine code: the type names exactly the register (VCC, EXEC, M0) or a memory pseudo-operand.
      const uint32_t v = single_value_of(t, s.type);
      if (!resolve_value(t, s.type, v, o)) {
        o.kind = OperandKind::Imm;
        o.imm = v;
      }
    } else {
      const Field* f = find_field(t, e, s.field);
      if (f == nullptr) return fail(c.pc, "ISA table inconsistency (operand field missing)");
      const uint64_t raw = extract(*f, c.words);
      if (s.field == FieldId::LITERAL) {
        o.kind = OperandKind::Literal;
        o.imm = static_cast<int64_t>(raw & 0xFFFFFFFFu);
        o.dwords = 1;
      } else if (s.type == OperandTypeId::OPR_LABEL) {
        o.kind = OperandKind::Label;
        o.imm = sign_extend(raw, 16);
      } else {
        uint32_t v = static_cast<uint32_t>(raw);
        if (e.variant == Variant::Sdwa && (s.field == FieldId::VSRC0 || s.field == FieldId::VSRC1)) {
          // SDWA S0/S1: "0 = source is VGPR, 1 = is SGPR" (ISA guide Tables 88/89). The 8-bit field then indexes
          // the VGPR half (256..511) or the scalar half (0..255) of the 9-bit source space of OPR_SRC_*.
          const auto sbit = c.fv(s.field == FieldId::VSRC0 ? FieldId::S0 : FieldId::S1);
          if (sbit && *sbit == 0) v += 256;
        }
        if (e.variant == Variant::Sdwa && e.sdst && s.field == FieldId::SDST) {
          // SDWAB SD: "Scalar destination type: 0 = VCC, 1 = normal SGPR" (ISA guide Table 89).
          const auto sd = c.fv(FieldId::SD);
          if (sd && *sd == 0) v = single_value_of(t, OperandTypeId::OPR_VCC);
        }
        if ((e.family == Family::GLOBAL || e.family == Family::SCRATCH || e.family == Family::FLAT) &&
            s.field == FieldId::SADDR && v == kSaddrDisabledAlt) {
          v = kSgprNull;
        }
        if (!resolve_value(t, s.type, v, o)) {
          const char* tname = t.operand_types[static_cast<size_t>(s.type)].name;
          char buf[192];
          std::snprintf(buf, sizeof buf, "%s (%s): operand value %u is not defined for %s", def.name, e.name, v,
                        tname != nullptr ? tname : "?");
          return fail(c.pc, buf);
        }
      }
      if (o.input && is_source_field(s.field)) {
        apply_source_mods(c, source_slot(s.field, sources_seen), o);
        ++sources_seen;
      }
    }
    inst.ops[inst.nops++] = o;
  }

  // ADDR width (ISA guide Table 51): "For GLOBAL_* and SCRATCH_* when SADDR is NULL: specifies an address" (64-bit
  // for GLOBAL), "when SADDR is not NULL: specifies an offset" ("a single VGPR has a 32 bit unsigned offset").
  // Scratch addresses are 32-bit. (With a scratch SADDR the VGPR is unused but still listed, as the XML does.)
  if (e.family == Family::GLOBAL || e.family == Family::SCRATCH) {
    bool saddr_off = true;
    for (size_t i = 0; i < inst.nops; ++i) {
      const Operand& o = inst.ops[i];
      if (o.field == FieldId::SADDR) saddr_off = o.kind == OperandKind::Special && o.index == kSgprNull;
    }
    for (size_t i = 0; i < inst.nops; ++i) {
      Operand& o = inst.ops[i];
      if (o.field == FieldId::ADDR) o.dwords = (e.family == Family::GLOBAL && saddr_off) ? 2 : 1;
    }
  }
  // FLAT/GLOBAL/SCRATCH atomics return the pre-op value only with GLC=1 ("For Atomics, GLC: 1 means return pre-op
  // value", ISA guide §9.1): without GLC the VDST field is not written, so it is not an operand.
  if ((inst.flags & inst_flag::Atomic) != 0 &&
      (e.family == Family::FLAT || e.family == Family::GLOBAL || e.family == Family::SCRATCH)) {
    const auto glc = c.fv(FieldId::GLC);
    if (glc && *glc == 0) {
      size_t w = 0;
      for (size_t i = 0; i < inst.nops; ++i) {
        if (inst.ops[i].field == FieldId::VDST && inst.ops[i].output) continue;
        inst.ops[w++] = inst.ops[i];
      }
      inst.nops = static_cast<uint8_t>(w);
    }
  }
  return inst;
}

}  // namespace

bool tables_available() { return isa::rdna2_tables() != nullptr; }

const isa::Encoding* encoding_of(const Instruction& inst) {
  const isa::Tables* t = isa::rdna2_tables();
  if (t == nullptr || inst.encoding >= t->encodings.size()) return nullptr;
  return &t->encodings[inst.encoding];
}

std::optional<uint64_t> field_value(const Instruction& inst, isa::FieldId id) {
  const isa::Tables* t = isa::rdna2_tables();
  const isa::Encoding* e = encoding_of(inst);
  if (t == nullptr || e == nullptr) return std::nullopt;
  const isa::Field* f = isa::find_field(*t, *e, id);
  if (f == nullptr) return std::nullopt;
  const size_t n = std::min<size_t>(inst.size / 4u, inst.words.size());
  return isa::extract(*f, std::span<const uint32_t>(inst.words.data(), n));
}

uint64_t branch_target(const Instruction& inst, const Operand& label) {
  return inst.pc + 4 + static_cast<uint64_t>(label.imm * 4);
}

namespace {

std::expected<Instruction, DecodeError> decode_one_impl(std::span<const uint8_t> code, uint64_t pc,
                                                        const DecodeOptions& options) {
  const isa::Tables* tp = isa::rdna2_tables();
  if (tp == nullptr) return fail(pc, isa::kTablesUnavailable);
  const isa::Tables& t = *tp;
  if (code.size() < 4) {
    return fail(pc, "truncated instruction: " + std::to_string(code.size()) + " byte(s) left, need at least 4");
  }
  std::array<uint32_t, kMaxInstructionDwords> words{};
  const size_t avail = std::min(code.size() / 4, words.size());
  for (size_t i = 0; i < avail; ++i) {
    words[i] = static_cast<uint32_t>(code[i * 4]) | static_cast<uint32_t>(code[i * 4 + 1]) << 8 |
               static_cast<uint32_t>(code[i * 4 + 2]) << 16 | static_cast<uint32_t>(code[i * 4 + 3]) << 24;
  }
  const uint32_t w0 = words[0];
  bool truncated = false;
  for (size_t ei = 0; ei < t.encodings.size(); ++ei) {
    const isa::Encoding& e = t.encodings[ei];
    const size_t id_end = size_t{e.first_identifier} + e.nidentifiers;
    if (id_end > t.identifiers.size()) return fail(pc, "ISA table inconsistency (identifier range)");
    const auto ids = t.identifiers.subspan(e.first_identifier, e.nidentifiers);
    if (!std::binary_search(ids.begin(), ids.end(), w0 & e.match_mask)) continue;
    const size_t ndw = e.bits / 32u;
    if (ndw > avail) {
      truncated = true;
      continue;
    }
    const std::span<const uint32_t> iw(words.data(), ndw);
    const isa::Field* opf = isa::find_field(t, e, isa::FieldId::OP);
    const uint64_t opcode = opf != nullptr ? isa::extract(*opf, iw) : 0;
    const size_t ie_end = size_t{e.first_inst_encoding} + e.ninst_encodings;
    if (ie_end > t.inst_encodings.size()) return fail(pc, "ISA table inconsistency (instruction encoding range)");
    const auto ies = t.inst_encodings.subspan(e.first_inst_encoding, e.ninst_encodings);
    auto it = std::lower_bound(ies.begin(), ies.end(), opcode,
                               [](const isa::InstEncoding& x, uint64_t op) { return x.opcode < op; });
    const Ctx ctx{t, e, iw, options, pc};
    for (; it != ies.end() && it->opcode == opcode; ++it) {
      if (isa::condition_holds(t, e, it->condition, iw)) return build(ctx, *it, ei);
    }
  }
  if (truncated) return fail(pc, "truncated instruction " + hex32(w0) + ": its encoding needs more bytes than remain");
  return fail(pc, "no RDNA2 encoding matches " + hex32(w0));
}

}  // namespace

std::expected<Instruction, DecodeError> decode_one(std::span<const uint8_t> code, uint64_t pc,
                                                   const DecodeOptions& options) {
  try {
    return decode_one_impl(code, pc, options);
  } catch (const std::bad_alloc&) {  // only error-message strings allocate
    return fail(pc, "out of memory");
  }
}

std::expected<std::vector<Instruction>, DecodeError> decode_stream(std::span<const uint8_t> code, uint64_t base_pc,
                                                                   const DecodeOptions& options) {
  try {
    std::vector<Instruction> out;
    // sizeof(Instruction) is 384 (x64 MSVC): reserving size/4 up front would demand 96x the input before decoding
    // anything (384 MB for a 4 MB stream that may fail at its first word). Reserve a bounded amount and let it grow.
    out.reserve(std::min<size_t>(code.size() / 4, size_t{1} << 12));
    size_t off = 0;
    while (off < code.size()) {
      auto r = decode_one(code.subspan(off), base_pc + off, options);
      if (!r) return std::unexpected(std::move(r.error()));
      if (r->size == 0) return fail(base_pc + off, "decoder made no progress");
      off += r->size;
      out.push_back(*r);
    }
    return out;
  } catch (const std::bad_alloc&) {
    return fail(base_pc, "out of memory while decoding");
  }
}

}  // namespace vi::gpu_xlat
