// Semantics registry and the operand helpers of semantics_internal.h.
#include <algorithm>
#include <string>
#include <vector>

#include "fp16.h"
#include "semantics_internal.h"

namespace vi::gpu_xlat::ir {

namespace {

// Scalar operand codes (ISA guide §5.2 Scalar ALU Operands, p.32-33).
constexpr uint16_t kNull = 125;    // "Reads return zero, writes are discarded"
constexpr uint16_t kSrcScc = 253;  // { zeros, SCC }

std::vector<Semantics> build_table() {
  std::vector<Semantics> all;
  for (auto part : {sem::salu_semantics(), sem::valu_semantics(), sem::memory_semantics()}) {
    all.insert(all.end(), part.begin(), part.end());
  }
  std::sort(all.begin(), all.end(),
            [](const Semantics& a, const Semantics& b) { return std::string_view(a.name) < b.name; });
  return all;
}

}  // namespace

std::span<const Semantics> semantics_table() {
  static const std::vector<Semantics> table = build_table();
  return table;
}

const Semantics* find_semantics(std::string_view name) {
  const auto t = semantics_table();
  const auto it = std::lower_bound(t.begin(), t.end(), name,
                                   [](const Semantics& s, std::string_view n) { return std::string_view(s.name) < n; });
  return it != t.end() && it->name == name ? &*it : nullptr;
}

namespace sem {

Operands::Operands(const Instruction& inst) {
  for (size_t i = 0; i < inst.nops; ++i) {
    const Operand& o = inst.ops[i];
    if (o.implicit) continue;
    if (o.output) out[nout++] = &o;
    if (o.input) in[nin++] = &o;
  }
}

ValueId c1(Lowering& l, bool v) { return l.emit(Op::Const, Type::I1, {}, v ? 1 : 0); }
ValueId c32(Lowering& l, uint32_t v) { return l.emit(Op::Const, Type::I32, {}, v); }
ValueId c64(Lowering& l, uint64_t v) { return l.emit(Op::Const, Type::I64, {}, v); }
ValueId op1(Lowering& l, Op op, Type t, ValueId a) { return l.emit(op, t, {a}); }
ValueId op2(Lowering& l, Op op, Type t, ValueId a, ValueId b) { return l.emit(op, t, {a, b}); }
ValueId op3(Lowering& l, Op op, Type t, ValueId a, ValueId b, ValueId c) { return l.emit(op, t, {a, b, c}); }
ValueId icmp(Lowering& l, Cmp c, ValueId a, ValueId b) {
  return l.emit(Op::ICmp, Type::I1, {a, b}, 0, static_cast<uint32_t>(c));
}
ValueId exec(Lowering& l) { return l.read(kVarExecLo); }
ValueId scc(Lowering& l) { return l.read(kVarScc); }
void write_scc(Lowering& l, ValueId i1) { l.write(kVarScc, i1); }

int64_t sext(uint64_t v, unsigned bits) {
  const uint64_t m = uint64_t{1} << (bits - 1);
  v &= (m << 1) - 1;
  return static_cast<int64_t>((v ^ m) - m);
}

uint64_t field(Lowering& l, const Instruction& inst, isa::FieldId id) {
  const auto v = field_value(inst, id);
  if (!v) l.fail("encoding has no expected field");
  return v.value_or(0);
}

namespace {

// Variable holding dword `d` of a register operand, if it is one the IR models.
bool var_of(const Operand& o, unsigned d, Var& v) {
  const unsigned idx = o.index + d;
  switch (o.kind) {
    case OperandKind::Sgpr:
      v = static_cast<Var>(idx);
      return idx < kSgprCount;
    case OperandKind::Vgpr:
      v = static_cast<Var>(kVarVgpr0 + idx);
      return idx < 256;
    case OperandKind::Special:
      v = static_cast<Var>(idx);
      return idx == kVarVccLo || idx == kVarVccLo + 1 || idx == kVarM0 || idx == kVarExecLo || idx == kVarExecLo + 1;
    default:
      return false;
  }
}

const char* describe(const Operand& o) { return o.name != nullptr ? o.name : "operand"; }

ValueId dword(Lowering& l, const Operand& o, unsigned d, bool wide) {
  switch (o.kind) {
    case OperandKind::Sgpr:
    case OperandKind::Vgpr:
    case OperandKind::Special: {
      if (o.kind == OperandKind::Special && o.index == kNull) return c32(l, 0);
      if (o.kind == OperandKind::Special && o.index == kSrcScc && !wide) return op1(l, Op::ZExt, Type::I32, scc(l));
      Var v;
      if (var_of(o, d, v)) return l.read(v);
      l.fail(std::string("unsupported source register ") + describe(o));
      return c32(l, 0);
    }
    case OperandKind::InlineConst:
      if (o.float_const && wide) {
        l.fail("64-bit float inline constants are not supported");
        return c32(l, 0);
      }
      if (d == 0) return c32(l, static_cast<uint32_t>(o.imm));
      return c32(l, o.imm < 0 ? 0xFFFFFFFFu : 0u);
    case OperandKind::Literal:
      if (wide) {
        l.fail("64-bit literal operands are not supported");
        return c32(l, 0);
      }
      return c32(l, static_cast<uint32_t>(o.imm));
    default:
      l.fail("operand is not a readable source");
      return c32(l, 0);
  }
}

// SDWA source select (ISA guide §13.3.7 Table 88, p.265): 0..3 byte, 4..5 word, 6 dword; SRCn_SEXT sign-extends.
ValueId sdwa_select(Lowering& l, const Instruction& inst, const Operand& o, ValueId x) {
  if (inst.variant != isa::Variant::Sdwa || (o.field != isa::FieldId::VSRC0 && o.field != isa::FieldId::VSRC1)) {
    return x;
  }
  const uint64_t sel = field(l, inst, o.field == isa::FieldId::VSRC0 ? isa::FieldId::SRC0_SEL : isa::FieldId::SRC1_SEL);
  if (sel == 6) return x;
  if (sel > 6) {
    l.fail("reserved SDWA source select");
    return x;
  }
  const uint32_t width = sel < 4 ? 8 : 16;
  const uint32_t offset = sel < 4 ? static_cast<uint32_t>(sel) * 8 : static_cast<uint32_t>(sel - 4) * 16;
  return op3(l, (o.mods & opmod::Sext) != 0 ? Op::BfeS : Op::BfeU, Type::I32, x, c32(l, offset), c32(l, width));
}

ValueId float_mods(Lowering& l, const Operand& o, Type t, ValueId x) {
  if ((o.mods & opmod::Abs) != 0) x = op1(l, Op::FAbs, t, x);
  if ((o.mods & opmod::Neg) != 0) x = op1(l, Op::FNeg, t, x);
  return x;
}

bool refuse_int_const_as_float(Lowering& l, const Operand& o) {
  if (o.kind == OperandKind::InlineConst && !o.float_const) {
    // The guide does not state how an integer inline constant reads as a float operand: refuse, never guess.
    l.fail("integer inline constant used as a float operand");
    return true;
  }
  return false;
}

}  // namespace

ValueId src_u32(Lowering& l, const Instruction& inst, const Operand& o) {
  if ((o.mods & (opmod::Neg | opmod::Abs)) != 0) l.fail("NEG/ABS modifiers on an integer operand");
  return sdwa_select(l, inst, o, dword(l, o, 0, false));
}

ValueId src_u64(Lowering& l, const Instruction&, const Operand& o) {
  if ((o.mods & (opmod::Neg | opmod::Abs)) != 0) l.fail("NEG/ABS modifiers on an integer operand");
  const ValueId lo = dword(l, o, 0, true);
  const ValueId hi = dword(l, o, 1, true);
  return op2(l, Op::Pack64, Type::I64, lo, hi);
}

ValueId src_f32(Lowering& l, const Instruction& inst, const Operand& o) {
  if (refuse_int_const_as_float(l, o)) return l.emit(Op::Bitcast, Type::F32, {c32(l, 0)});
  const ValueId bits = sdwa_select(l, inst, o, dword(l, o, 0, false));
  return float_mods(l, o, Type::F32, op1(l, Op::Bitcast, Type::F32, bits));
}

ValueId src_f16(Lowering& l, const Instruction& inst, const Operand& o) {
  if (refuse_int_const_as_float(l, o)) return l.emit(Op::Bitcast, Type::F16, {c32(l, 0)});
  ValueId bits;
  if (o.kind == OperandKind::InlineConst) {
    bits = c32(l, fp::f32_to_f16(static_cast<uint32_t>(o.imm)));  // inline float constants are exact in binary16
  } else {
    bits = sdwa_select(l, inst, o, dword(l, o, 0, false));
  }
  return float_mods(l, o, Type::F16, op1(l, Op::Bitcast, Type::F16, bits));
}

ValueId src_mask(Lowering& l, const Instruction& inst, const Operand& o) {
  if (o.kind != OperandKind::Sgpr && o.kind != OperandKind::Special) l.fail("lane-mask operand is not a scalar register");
  return src_u32(l, inst, o);
}

void write_vdst(Lowering& l, const Instruction& inst, const Operand& d, ValueId value32) {
  if (d.kind != OperandKind::Vgpr || d.index >= 256) {
    l.fail("vector destination is not a VGPR");
    return;
  }
  const Var v = static_cast<Var>(kVarVgpr0 + d.index);
  if (inst.variant == isa::Variant::Sdwa) {
    // DST_SEL (same codes as the source select) and DST_U: 0 pad with zeros, 1 sign-extend, 2 preserve
    // (ISA guide §13.3.7 Table 88, p.265-266).
    const uint64_t sel = field(l, inst, isa::FieldId::DST_SEL);
    const uint64_t unused = field(l, inst, isa::FieldId::DST_UNUSED);
    if (sel > 6 || unused > 2) {
      l.fail("reserved SDWA destination select");
      return;
    }
    if (sel != 6) {
      const uint32_t width = sel < 4 ? 8 : 16;
      const uint32_t offset = sel < 4 ? static_cast<uint32_t>(sel) * 8 : static_cast<uint32_t>(sel - 4) * 16;
      const uint32_t mask = ((1u << width) - 1u) << offset;
      const ValueId field_bits =
          op2(l, Op::And, Type::I32, op2(l, Op::Shl, Type::I32, value32, c32(l, offset)), c32(l, mask));
      ValueId rest;
      if (unused == 2) {
        rest = op2(l, Op::And, Type::I32, l.read(v), c32(l, ~mask));
      } else if (unused == 1 && offset + width < 32) {  // sign of the field fills the bits above it
        const ValueId sign = op3(l, Op::BfeS, Type::I32, value32, c32(l, width - 1), c32(l, 1));
        rest = op2(l, Op::And, Type::I32, sign, c32(l, ~0u << (offset + width)));
      } else {
        rest = c32(l, 0);
      }
      value32 = op2(l, Op::Or, Type::I32, field_bits, rest);
    }
  }
  l.write(v, op3(l, Op::Predicate, Type::I32, exec(l), value32, l.read(v)));
}

void write_vdst64(Lowering& l, const Instruction& inst, const Operand& d, ValueId value64) {
  if (inst.variant == isa::Variant::Sdwa) l.fail("SDWA with a 64-bit destination");
  Operand hi = d;
  hi.index = static_cast<uint16_t>(d.index + 1);
  write_vdst(l, inst, d, op1(l, Op::Trunc, Type::I32, value64));
  write_vdst(l, inst, hi, op1(l, Op::Hi32, Type::I32, value64));
}

void write_sdst(Lowering& l, const Operand& d, ValueId value32) {
  if (d.kind == OperandKind::Special && d.index == kNull) return;
  Var v;
  if (!var_of(d, 0, v) || d.kind == OperandKind::Vgpr) {
    l.fail(std::string("unsupported scalar destination ") + describe(d));
    return;
  }
  l.write(v, value32);
}

void write_sdst64(Lowering& l, const Operand& d, ValueId value64) {
  if (d.kind == OperandKind::Special && d.index == kNull) return;
  Operand hi = d;
  hi.index = static_cast<uint16_t>(d.index + 1);
  write_sdst(l, d, op1(l, Op::Trunc, Type::I32, value64));
  write_sdst(l, hi, op1(l, Op::Hi32, Type::I32, value64));
}

void write_lane_mask(Lowering& l, const Operand& d, ValueId cond_i1) {
  write_sdst(l, d, op2(l, Op::Ballot, Type::LaneMask32, cond_i1, exec(l)));
}

}  // namespace sem
}  // namespace vi::gpu_xlat::ir
