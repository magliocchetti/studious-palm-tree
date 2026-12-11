// Scalar ALU and program-control semantics (SOP1, SOP2, SOPC, SOPP). Page numbers are the printed pages of the RDNA2
// ISA reference guide (docs/vendor/amd_rdna2_isa.pdf).
#include "semantics_internal.h"

namespace vi::gpu_xlat::ir::sem {

namespace {

constexpr Type I32 = Type::I32;
constexpr Type I64 = Type::I64;

// Result type of a 32-bit logic op: a lane mask stays a lane mask (EXEC / VCC arithmetic), anything else is I32.
Type logic_type(const Lowering& l, ValueId a, ValueId b) {
  const auto& insts = l.kernel().insts;
  return insts[a].type == Type::LaneMask32 || insts[b].type == Type::LaneMask32 ? Type::LaneMask32 : I32;
}

// D = op(S0, S1); SCC = (D != 0).
template <Op kOp, bool kInvertS1 = false>
void bitwise_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId a = src_u32(l, inst, *o.in[0]);
  ValueId b = src_u32(l, inst, *o.in[1]);
  const Type t = logic_type(l, a, b);
  if (kInvertS1) b = op1(l, Op::Not, t, b);
  const ValueId d = op2(l, kOp, t, a, b);
  write_sdst(l, *o.out[0], d);
  write_scc(l, icmp(l, Cmp::Ne, d, c32(l, 0)));
}

void s_mov_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  write_sdst(l, *o.out[0], src_u32(l, inst, *o.in[0]));
}

void s_lshl_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId d = op2(l, Op::Shl, I32, src_u32(l, inst, *o.in[0]), src_u32(l, inst, *o.in[1]));
  write_sdst(l, *o.out[0], d);
  write_scc(l, icmp(l, Cmp::Ne, d, c32(l, 0)));
}

void s_lshl_b64(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId d = op2(l, Op::Shl, I64, src_u64(l, inst, *o.in[0]), src_u32(l, inst, *o.in[1]));
  write_sdst64(l, *o.out[0], d);
  write_scc(l, icmp(l, Cmp::Ne, d, c64(l, 0)));
}

// S_ADD_U32 / S_ADDC_U32: the carry-out is bit 32 of the 64-bit sum.
template <bool kCarryIn>
void s_add_u32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  ValueId sum = op2(l, Op::Add, I64, op1(l, Op::ZExt, I64, src_u32(l, inst, *o.in[0])),
                    op1(l, Op::ZExt, I64, src_u32(l, inst, *o.in[1])));
  if (kCarryIn) sum = op2(l, Op::Add, I64, sum, op1(l, Op::ZExt, I64, scc(l)));
  write_sdst(l, *o.out[0], op1(l, Op::Trunc, I32, sum));
  write_scc(l, icmp(l, Cmp::Ne, op1(l, Op::Hi32, I32, sum), c32(l, 0)));
}

// S_ADD_I32: SCC = signed overflow = the operands share a sign that the result does not.
void s_add_i32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId a = src_u32(l, inst, *o.in[0]);
  const ValueId b = src_u32(l, inst, *o.in[1]);
  const ValueId d = op2(l, Op::Add, I32, a, b);
  write_sdst(l, *o.out[0], d);
  const ValueId ovf = op2(l, Op::And, I32, op1(l, Op::Not, I32, op2(l, Op::Xor, I32, a, b)), op2(l, Op::Xor, I32, a, d));
  write_scc(l, icmp(l, Cmp::Slt, ovf, c32(l, 0)));
}

void s_cselect_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId a = src_u32(l, inst, *o.in[0]);
  const ValueId b = src_u32(l, inst, *o.in[1]);
  write_sdst(l, *o.out[0], op3(l, Op::Select, logic_type(l, a, b), scc(l), a, b));
}

template <Cmp kCmp>
void s_cmp_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  write_scc(l, icmp(l, kCmp, src_u32(l, inst, *o.in[0]), src_u32(l, inst, *o.in[1])));
}

// D = EXEC; EXEC = S0 & EXEC (ANDN2: S0 & ~EXEC); SCC = (EXEC != 0).
template <bool kAndN2>
void s_saveexec_b32(Lowering& l, const Instruction& inst) {
  const Operands o(inst);
  const ValueId s0 = src_u32(l, inst, *o.in[0]);
  const ValueId old = exec(l);
  const ValueId e = op2(l, Op::And, Type::LaneMask32, s0, kAndN2 ? op1(l, Op::Not, Type::LaneMask32, old) : old);
  write_sdst(l, *o.out[0], old);
  l.write(kVarExecLo, e);
  write_scc(l, icmp(l, Cmp::Ne, e, c32(l, 0)));
}

template <Cmp kCmp>
void s_cbranch_exec(Lowering& l, const Instruction&) {
  l.branch_if(icmp(l, kCmp, exec(l), c32(l, 0)));
}

void s_barrier(Lowering& l, const Instruction&) { l.emit(Op::Barrier, Type::None, {}); }

// Successor edges come from the CFG; the IR terminator is emitted by the translator.
void control_only(Lowering&, const Instruction&) {}

const Semantics kTable[] = {
    {"S_ADDC_U32", "§12.1 SOP2 Instructions, p.102: D = S0 + S1 + SCC; SCC = carry-out", s_add_u32<true>},
    {"S_ADD_I32", "§12.1 SOP2 Instructions, p.102: D = S0 + S1; SCC = signed overflow", s_add_i32},
    {"S_ADD_U32", "§12.1 SOP2 Instructions, p.102: D = S0 + S1; SCC = carry-out", s_add_u32<false>},
    {"S_ANDN2_B32", "§12.1 SOP2 Instructions, p.103: D = S0 & ~S1; SCC = (D != 0)", bitwise_b32<Op::And, true>},
    {"S_ANDN2_SAVEEXEC_B32", "§12.3 SOP1 Instructions, p.121: D = EXEC; EXEC = S0 & ~EXEC; SCC = (EXEC != 0)",
     s_saveexec_b32<true>},
    {"S_AND_B32", "§12.1 SOP2 Instructions, p.103: D = S0 & S1; SCC = (D != 0)", bitwise_b32<Op::And>},
    {"S_AND_SAVEEXEC_B32", "§12.3 SOP1 Instructions, p.120: D = EXEC; EXEC = S0 & EXEC; SCC = (EXEC != 0)",
     s_saveexec_b32<false>},
    {"S_BARRIER", "§12.5 SOPP Instructions, p.125: waits for the surviving waves of the work-group", s_barrier},
    {"S_CBRANCH_EXECNZ", "§12.5 SOPP Instructions, p.125: branch if EXEC != 0", s_cbranch_exec<Cmp::Ne>},
    {"S_CBRANCH_EXECZ", "§12.5 SOPP Instructions, p.125: branch if EXEC == 0", s_cbranch_exec<Cmp::Eq>},
    {"S_CLAUSE", "§12.5 SOPP Instructions, p.128: clause hint, no architectural effect", control_only},
    {"S_CMP_GT_U32", "§12.4 SOPC Instructions, p.123: SCC = (S0.u > S1.u)", s_cmp_b32<Cmp::Ugt>},
    {"S_CSELECT_B32", "§12.1 SOP2 Instructions, p.103: D = SCC ? S0 : S1", s_cselect_b32},
    {"S_ENDPGM", "§12.5 SOPP Instructions, p.124: end of program (IR End)", control_only},
    {"S_LSHL_B32", "§12.1 SOP2 Instructions, p.104: D = S0 << S1[4:0]; SCC = (D != 0)", s_lshl_b32},
    {"S_LSHL_B64", "§12.1 SOP2 Instructions, p.104: D.u64 = S0.u64 << S1[5:0]; SCC = (D != 0)", s_lshl_b64},
    {"S_MOV_B32", "§12.3 SOP1 Instructions, p.111: D = S0", s_mov_b32},
    {"S_NOP", "§12.5 SOPP Instructions, p.124: wait states only (hazard padding), no architectural effect",
     control_only},
    {"S_OR_B32", "§12.1 SOP2 Instructions, p.103: D = S0 | S1; SCC = (D != 0)", bitwise_b32<Op::Or>},
    {"S_WAITCNT",
     "§12.5 SOPP Instructions, p.125: waits for outstanding memory counters; IR memory operations complete in "
     "order, so nothing is outstanding",
     control_only},
    {"S_XOR_B32", "§12.1 SOP2 Instructions, p.103: D = S0 ^ S1; SCC = (D != 0)", bitwise_b32<Op::Xor>},
};

}  // namespace

std::span<const Semantics> salu_semantics() { return kTable; }

}  // namespace vi::gpu_xlat::ir::sem
