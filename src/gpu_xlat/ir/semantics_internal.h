#pragma once
// Helpers shared by the semantics_*.cpp tables: operand reads (inline constants, literals, modifiers, SDWA source
// selection), predicated VGPR writes and scalar writes. Errors are reported through Lowering::fail (sticky), so the
// per-opcode lowerings stay straight-line code.
#include <array>
#include <cstdint>
#include <span>

#include "vi/gpu_xlat/semantics.h"

namespace vi::gpu_xlat::ir::sem {

// Scalar operand code NULL (ISA guide §5.2 Scalar ALU Operands, p.32): "Reads return zero, writes are discarded";
// as SADDR / SOFFSET it disables the operand.
inline constexpr uint16_t kNull = 125;

// Non-implicit operands in XML order, split by direction (implicit EXEC / M0 / SCC / memory pseudo-operands are
// handled by each lowering explicitly).
struct Operands {
  explicit Operands(const Instruction& inst);
  std::array<const Operand*, kMaxOperands> in{};
  std::array<const Operand*, kMaxOperands> out{};
  size_t nin = 0;
  size_t nout = 0;
};

ValueId c32(Lowering& l, uint32_t v);
ValueId c64(Lowering& l, uint64_t v);
ValueId op1(Lowering& l, Op op, Type t, ValueId a);
ValueId op2(Lowering& l, Op op, Type t, ValueId a, ValueId b);
ValueId op3(Lowering& l, Op op, Type t, ValueId a, ValueId b, ValueId c);
ValueId icmp(Lowering& l, Cmp c, ValueId a, ValueId b);
ValueId exec(Lowering& l);
ValueId scc(Lowering& l);
void write_scc(Lowering& l, ValueId i1);

// Raw-bit sources (Neg/Abs modifiers are refused: integer semantics). 64-bit reads take a register pair; integer
// inline constants are sign-extended (ISA guide §6.2.1, p.42-43); 64-bit literals are refused.
ValueId src_u32(Lowering& l, const Instruction& inst, const Operand& o);
ValueId src_u64(Lowering& l, const Instruction& inst, const Operand& o);
// Float sources: bits reinterpreted, then |x| (ABS) and -x (NEG), ABS first (VOP3 / SDWA modifiers). Integer inline
// constants are refused as float operands; float inline constants are exact in binary16 as well.
ValueId src_f32(Lowering& l, const Instruction& inst, const Operand& o);
ValueId src_f16(Lowering& l, const Instruction& inst, const Operand& o);
// Lane-mask source (carry-in, V_CNDMASK selector): one SGPR in wave32.
ValueId src_mask(Lowering& l, const Instruction& inst, const Operand& o);

// VGPR destination: Predicate(EXEC, value, old) per dword, SDWA DST_SEL / DST_UNUSED applied.
void write_vdst(Lowering& l, const Instruction& inst, const Operand& d, ValueId value32);
void write_vdst64(Lowering& l, const Instruction& inst, const Operand& d, ValueId value64);
// Scalar destination (SGPR, VCC, EXEC, M0; NULL discards): unpredicated variable writes.
void write_sdst(Lowering& l, const Operand& d, ValueId value32);
void write_sdst64(Lowering& l, const Operand& d, ValueId value64);
// Lane-mask result of a VALU instruction (compare, carry-out): active lanes only (ISA guide §3.9, p.19).
void write_lane_mask(Lowering& l, const Operand& d, ValueId cond_i1);

int64_t sext(uint64_t v, unsigned bits);
uint64_t field(Lowering& l, const Instruction& inst, isa::FieldId id);  // fails when the encoding lacks it

std::span<const Semantics> salu_semantics();
std::span<const Semantics> valu_semantics();
std::span<const Semantics> memory_semantics();

}  // namespace vi::gpu_xlat::ir::sem
