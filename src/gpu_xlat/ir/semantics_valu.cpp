// Vector ALU semantics (VOP1, VOP2, VOP3A/B, VOPC; their SDWA forms through the operand helpers). Page numbers are
// the printed pages of the RDNA2 ISA reference guide (docs/vendor/amd_rdna2_isa.pdf). Every VGPR result is written
// under EXEC (§6.2.2, p.43); compare and carry-out masks hold active lanes only (§3.9, p.19).
#include "semantics_internal.h"

namespace vi::gpu_xlat::ir::sem {

namespace {

constexpr Type I32 = Type::I32;
constexpr Type I64 = Type::I64;
constexpr Type F32 = Type::F32;
constexpr Type F16 = Type::F16;

ValueId zext64(Lowering& l, ValueId x) { return op1(l, Op::ZExt, I64, x); }
ValueId f32_bits(Lowering& l, ValueId f) { return op1(l, Op::Bitcast, I32, f); }
// binary16 results land in bits 15:0 with bits 31:16 zero. Whether VOP1/VOP2 16-bit results preserve or clear the
// high half on gfx10.3 is (unverified): the guide's pseudo-code writes D.f16 only; the corpus never reads it.
ValueId f16_bits(Lowering& l, ValueId h) { return op1(l, Op::Bitcast, I32, h); }

// D = op(S0, S1) on raw 32-bit values.
template <Op kOp, bool kReversed = false>
void vop_u32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId s0 = src_u32(l, inst, *o.in[0]);
  const ValueId s1 = src_u32(l, inst, *o.in[1]);
  write_vdst(l, inst, *o.out[0], kReversed ? op2(l, kOp, I32, s1, s0) : op2(l, kOp, I32, s0, s1));
}

// 64-bit shifts with the count first: D.u64 = S1.u64 op S0[5:0].
template <Op kOp>
void vop_shift_rev_b64(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId count = src_u32(l, inst, *o.in[0]);
  write_vdst64(l, inst, *o.out[0], op2(l, kOp, I64, src_u64(l, inst, *o.in[1]), count));
}

template <Op kOp>
void vop_f32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId d = op2(l, kOp, F32, src_f32(l, inst, *o.in[0]), src_f32(l, inst, *o.in[1]));
  write_vdst(l, inst, *o.out[0], f32_bits(l, d));
}

void v_mov_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  write_vdst(l, inst, *o.out[0], src_u32(l, inst, *o.in[0]));
}

void v_readfirstlane_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  write_sdst(l, *o.out[0], op2(l, Op::ReadFirstLane, I32, src_u32(l, inst, *o.in[0]), exec(l)));
}

void v_cvt_f32_u32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  write_vdst(l, inst, *o.out[0], f32_bits(l, op1(l, Op::CvtU32ToF32, F32, src_u32(l, inst, *o.in[0]))));
}

void v_cvt_f16_f32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  write_vdst(l, inst, *o.out[0], f16_bits(l, op1(l, Op::CvtF32ToF16, F16, src_f32(l, inst, *o.in[0]))));
}

void v_cvt_f32_f16(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  write_vdst(l, inst, *o.out[0], f32_bits(l, op1(l, Op::CvtF16ToF32, F32, src_f16(l, inst, *o.in[0]))));
}

void v_floor_f32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  write_vdst(l, inst, *o.out[0], f32_bits(l, op1(l, Op::FFloor, F32, src_f32(l, inst, *o.in[0]))));
}

void v_mul_f16(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId d = op2(l, Op::FMul, F16, src_f16(l, inst, *o.in[0]), src_f16(l, inst, *o.in[1]));
  write_vdst(l, inst, *o.out[0], f16_bits(l, d));
}

void v_fma_f32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId d =
      op3(l, Op::Fma, F32, src_f32(l, inst, *o.in[0]), src_f32(l, inst, *o.in[1]), src_f32(l, inst, *o.in[2]));
  write_vdst(l, inst, *o.out[0], f32_bits(l, d));
}

// D = VCC[lane] ? S1 : S0 (the VOP3 form takes the mask from S2).
void v_cndmask_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId s0 = src_u32(l, inst, *o.in[0]);
  const ValueId s1 = src_u32(l, inst, *o.in[1]);
  const ValueId bit = op1(l, Op::LaneBit, Type::I1, src_mask(l, inst, *o.in[2]));
  write_vdst(l, inst, *o.out[0], op3(l, Op::Select, I32, bit, s1, s0));
}

// V_ADD_CO_U32: D = S0 + S1, carry-out to VCC / SDST. V_SUB_CO_U32: D = S0 - S1, borrow = (S1 > S0).
template <bool kSub>
void v_addsub_co_u32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId a = src_u32(l, inst, *o.in[0]);
  const ValueId b = src_u32(l, inst, *o.in[1]);
  const ValueId d = op2(l, kSub ? Op::Sub : Op::Add, I32, a, b);
  write_vdst(l, inst, *o.out[0], d);
  write_lane_mask(l, *o.out[1], kSub ? icmp(l, Cmp::Ugt, b, a) : icmp(l, Cmp::Ult, d, a));
}

// V_ADD_CO_CI_U32: D = S0 + S1 + CI, CO = carry. V_SUB_CO_CI_U32: D = S0 - S1 - CI, CO = (S1 + CI > S0).
template <bool kSub>
void v_addsub_co_ci_u32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId a = zext64(l, src_u32(l, inst, *o.in[0]));
  const ValueId b = zext64(l, src_u32(l, inst, *o.in[1]));
  const ValueId ci = zext64(l, op1(l, Op::LaneBit, Type::I1, src_mask(l, inst, *o.in[2])));
  ValueId d;
  ValueId carry;
  if (kSub) {
    const ValueId subtrahend = op2(l, Op::Add, I64, b, ci);
    d = op2(l, Op::Sub, I64, a, subtrahend);
    carry = icmp(l, Cmp::Ugt, subtrahend, a);
  } else {
    d = op2(l, Op::Add, I64, op2(l, Op::Add, I64, a, b), ci);
    carry = icmp(l, Cmp::Ne, op1(l, Op::Hi32, I32, d), c32(l, 0));
  }
  write_vdst(l, inst, *o.out[0], op1(l, Op::Trunc, I32, d));
  write_lane_mask(l, *o.out[1], carry);
}

// {CO, D.u64} = S0.u32 * S1.u32 + S2.u64; the product fits in 64 bits, so CO = (D < S2).
void v_mad_u64_u32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId p = op2(l, Op::Mul, I64, zext64(l, src_u32(l, inst, *o.in[0])), zext64(l, src_u32(l, inst, *o.in[1])));
  const ValueId s2 = src_u64(l, inst, *o.in[2]);
  const ValueId d = op2(l, Op::Add, I64, p, s2);
  write_vdst64(l, inst, *o.out[0], d);
  write_lane_mask(l, *o.out[1], icmp(l, Cmp::Ult, d, s2));
}

// D = S0[23:0] * S1[23:0] + S2 (low 32 bits).
void v_mad_u32_u24(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId m24 = c32(l, 0xFFFFFFu);
  const ValueId a = op2(l, Op::And, I32, src_u32(l, inst, *o.in[0]), m24);
  const ValueId b = op2(l, Op::And, I32, src_u32(l, inst, *o.in[1]), m24);
  write_vdst(l, inst, *o.out[0], op2(l, Op::Add, I32, op2(l, Op::Mul, I32, a, b), src_u32(l, inst, *o.in[2])));
}

void v_add3_u32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId ab = op2(l, Op::Add, I32, src_u32(l, inst, *o.in[0]), src_u32(l, inst, *o.in[1]));
  write_vdst(l, inst, *o.out[0], op2(l, Op::Add, I32, ab, src_u32(l, inst, *o.in[2])));
}

// D = (S0 << S1[4:0]) + S2.
void v_lshl_add_u32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId sh = op2(l, Op::Shl, I32, src_u32(l, inst, *o.in[0]), src_u32(l, inst, *o.in[1]));
  write_vdst(l, inst, *o.out[0], op2(l, Op::Add, I32, sh, src_u32(l, inst, *o.in[2])));
}

// D = (S0 & S1) | (~S0 & S2).
void v_bfi_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId m = src_u32(l, inst, *o.in[0]);
  const ValueId a = op2(l, Op::And, I32, m, src_u32(l, inst, *o.in[1]));
  const ValueId b = op2(l, Op::And, I32, op1(l, Op::Not, I32, m), src_u32(l, inst, *o.in[2]));
  write_vdst(l, inst, *o.out[0], op2(l, Op::Or, I32, a, b));
}

// Bitfield extract, S0 = data, S1 = offset, S2 = width. The guide's V_BFE_I32 pseudo-code shows no sign extension;
// the signed form sign-extends the field (as LLVM's AMDGPU backend relies on, and as corpus k07 checks against its
// C++ reference).
template <Op kOp>
void v_bfe(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  write_vdst(l, inst, *o.out[0],
             op3(l, kOp, I32, src_u32(l, inst, *o.in[0]), src_u32(l, inst, *o.in[1]), src_u32(l, inst, *o.in[2])));
}

// VOPC: the result mask goes to VCC (VOPC) or an SGPR (VOP3).
template <Cmp kCmp, bool kWide = false>
void v_cmp(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId a = kWide ? src_u64(l, inst, *o.in[0]) : src_u32(l, inst, *o.in[0]);
  const ValueId b = kWide ? src_u64(l, inst, *o.in[1]) : src_u32(l, inst, *o.in[1]);
  write_lane_mask(l, *o.out[0], icmp(l, kCmp, a, b));
}

// V_CMPX: EXEC[lane] = compare result; on RDNA2 VCC is not written (the only outputs are EXEC).
template <Cmp kCmp>
void v_cmpx(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId c = icmp(l, kCmp, src_u32(l, inst, *o.in[0]), src_u32(l, inst, *o.in[1]));
  l.write(kVarExecLo, op2(l, Op::Ballot, Type::LaneMask32, c, exec(l)));
}

const Semantics kTable[] = {
    {"V_ADD3_U32", "§12.12 VOP3A & VOP3B Instructions, p.185: D = S0 + S1 + S2", v_add3_u32},
    {"V_ADD_CO_CI_U32", "§12.7 VOP2 Instructions, p.134: D = S0 + S1 + VCC; VCC = carry-out", v_addsub_co_ci_u32<false>},
    {"V_ADD_CO_U32", "§12.12 VOP3A & VOP3B Instructions, p.179: D = S0 + S1; VCC = carry-out", v_addsub_co_u32<false>},
    {"V_ADD_F32", "§12.7 VOP2 Instructions, p.131: D.f = S0.f + S1.f", vop_f32<Op::FAdd>},
    {"V_ADD_NC_U32", "§12.7 VOP2 Instructions, p.134: D = S0 + S1, no carry", vop_u32<Op::Add>},
    {"V_AND_B32", "§12.7 VOP2 Instructions, p.133: D = S0 & S1", vop_u32<Op::And>},
    {"V_ASHRREV_I32", "§12.7 VOP2 Instructions, p.133: D.i = S1.i >> S0[4:0]", vop_u32<Op::AShr, true>},
    {"V_ASHRREV_I64", "§12.12 VOP3A & VOP3B Instructions, p.178: D.i64 = S1.i64 >> S0[5:0]",
     vop_shift_rev_b64<Op::AShr>},
    {"V_BFE_I32", "§12.12 VOP3A & VOP3B Instructions, p.169: signed bitfield extract (sign-extended, see note)",
     v_bfe<Op::BfeS>},
    {"V_BFE_U32", "§12.12 VOP3A & VOP3B Instructions, p.169: D = (S0 >> S1[4:0]) & ((1 << S2[4:0]) - 1)",
     v_bfe<Op::BfeU>},
    {"V_BFI_B32", "§12.12 VOP3A & VOP3B Instructions, p.169: D = (S0 & S1) | (~S0 & S2)", v_bfi_b32},
    {"V_CMPX_GT_U32", "§12.9 VOPC Instructions, p.160: EXEC[lane] = (S0.u > S1.u)", v_cmpx<Cmp::Ugt>},
    {"V_CMPX_LT_I32", "§12.9 VOPC Instructions, p.156: EXEC[lane] = (S0.i < S1.i)", v_cmpx<Cmp::Slt>},
    {"V_CMPX_NE_U32", "§12.9 VOPC Instructions, p.160: EXEC[lane] = (S0.u != S1.u)", v_cmpx<Cmp::Ne>},
    {"V_CMP_EQ_U32", "§12.9 VOPC Instructions, p.159: D[lane] = (S0.u == S1.u)", v_cmp<Cmp::Eq>},
    {"V_CMP_GT_U32", "§12.9 VOPC Instructions, p.159: D[lane] = (S0.u > S1.u)", v_cmp<Cmp::Ugt>},
    {"V_CMP_LT_I64", "§12.9 VOPC Instructions, p.158: D[lane] = (S0.i64 < S1.i64)", v_cmp<Cmp::Slt, true>},
    {"V_CMP_NE_U32", "§12.9 VOPC Instructions, p.159: D[lane] = (S0.u != S1.u)", v_cmp<Cmp::Ne>},
    {"V_CNDMASK_B32", "§12.7 VOP2 Instructions, p.131: D = VCC[lane] ? S1 : S0", v_cndmask_b32},
    {"V_CVT_F16_F32", "§12.8 VOP1 Instructions, p.138: D.f16 = flt32_to_flt16(S0.f), nearest even", v_cvt_f16_f32},
    {"V_CVT_F32_F16", "§12.8 VOP1 Instructions, p.138: D.f = flt16_to_flt32(S0.f16), exact", v_cvt_f32_f16},
    {"V_CVT_F32_U32", "§12.8 VOP1 Instructions, p.138: D.f = (float)S0.u, nearest even", v_cvt_f32_u32},
    {"V_FLOOR_F32", "§12.8 VOP1 Instructions, p.140: D.f = floor(S0.f)", v_floor_f32},
    {"V_FMA_F32", "§12.12 VOP3A & VOP3B Instructions, p.169: D.f = S0.f * S1.f + S2.f, single rounding", v_fma_f32},
    {"V_LSHLREV_B32", "§12.7 VOP2 Instructions, p.133: D = S1 << S0[4:0]", vop_u32<Op::Shl, true>},
    {"V_LSHLREV_B64", "§12.12 VOP3A & VOP3B Instructions, p.178: D.u64 = S1.u64 << S0[5:0]",
     vop_shift_rev_b64<Op::Shl>},
    {"V_LSHL_ADD_U32", "§12.12 VOP3A & VOP3B Instructions, p.181: D = (S0 << S1[4:0]) + S2", v_lshl_add_u32},
    {"V_LSHRREV_B32", "§12.7 VOP2 Instructions, p.133: D = S1 >> S0[4:0]", vop_u32<Op::LShr, true>},
    {"V_LSHRREV_B64", "§12.12 VOP3A & VOP3B Instructions, p.178: D.u64 = S1.u64 >> S0[5:0]",
     vop_shift_rev_b64<Op::LShr>},
    {"V_MAD_U32_U24", "§12.12 VOP3A & VOP3B Instructions, p.167: D = S0[23:0] * S1[23:0] + S2", v_mad_u32_u24},
    {"V_MAD_U64_U32", "§12.12 VOP3A & VOP3B Instructions, p.178: {VCC, D.u64} = S0.u32 * S1.u32 + S2.u64",
     v_mad_u64_u32},
    {"V_MAX_F32", "§12.7 VOP2 Instructions, p.133: IEEE max with the guide's NaN / signed-zero rules", vop_f32<Op::FMax>},
    {"V_MAX_I32", "§12.7 VOP2 Instructions, p.133: D.i = max(S0.i, S1.i)", vop_u32<Op::SMax>},
    {"V_MAX_U32", "§12.7 VOP2 Instructions, p.133: D.u = max(S0.u, S1.u)", vop_u32<Op::UMax>},
    {"V_MIN_F32", "§12.7 VOP2 Instructions, p.132: IEEE min with the guide's NaN / signed-zero rules", vop_f32<Op::FMin>},
    {"V_MIN_I32", "§12.7 VOP2 Instructions, p.133: D.i = min(S0.i, S1.i)", vop_u32<Op::SMin>},
    {"V_MIN_U32", "§12.7 VOP2 Instructions, p.133: D.u = min(S0.u, S1.u)", vop_u32<Op::UMin>},
    {"V_MOV_B32", "§12.8 VOP1 Instructions, p.137: D = S0", v_mov_b32},
    {"V_MUL_F16", "§12.7 VOP2 Instructions, p.135: D.f16 = S0.f16 * S1.f16 (high half: see f16_bits)", v_mul_f16},
    {"V_MUL_F32", "§12.7 VOP2 Instructions, p.131: D.f = S0.f * S1.f", vop_f32<Op::FMul>},
    {"V_MUL_HI_I32", "§12.12 VOP3A & VOP3B Instructions, p.175: D.i = (S0.i * S1.i) >> 32", vop_u32<Op::MulHiS>},
    {"V_MUL_HI_U32", "§12.12 VOP3A & VOP3B Instructions, p.174: D.u = (S0.u * S1.u) >> 32", vop_u32<Op::MulHiU>},
    {"V_MUL_LO_U32", "§12.12 VOP3A & VOP3B Instructions, p.174: D.u = S0.u * S1.u (low 32 bits)", vop_u32<Op::Mul>},
    {"V_OR_B32", "§12.7 VOP2 Instructions, p.133: D = S0 | S1", vop_u32<Op::Or>},
    {"V_READFIRSTLANE_B32",
     "§12.8 VOP1 Instructions, p.137: SGPR D = S0 of the first active lane (lane 0 if EXEC is zero)",
     v_readfirstlane_b32},
    {"V_SUB_CO_CI_U32", "§12.7 VOP2 Instructions, p.134: D = S0 - S1 - VCC; VCC = (S1 + VCC > S0)",
     v_addsub_co_ci_u32<true>},
    {"V_SUB_CO_U32", "§12.12 VOP3A & VOP3B Instructions, p.179: D = S0 - S1; VCC = (S1 > S0)", v_addsub_co_u32<true>},
    {"V_SUB_F32", "§12.7 VOP2 Instructions, p.131: D.f = S0.f - S1.f", vop_f32<Op::FSub>},
    {"V_SUB_NC_U32", "§12.7 VOP2 Instructions, p.134: D = S0 - S1, no carry", vop_u32<Op::Sub>},
    {"V_XOR_B32", "§12.7 VOP2 Instructions, p.133: D = S0 ^ S1", vop_u32<Op::Xor>},
};

}  // namespace

std::span<const Semantics> valu_semantics() { return kTable; }

}  // namespace vi::gpu_xlat::ir::sem
