#pragma once
// Per-opcode semantics of RDNA2 instructions, hand-written for EXACTLY the opcode set of the gfx1030 corpus
// (test_ir_build compares the two sets). Each entry cites the section and printed page of the RDNA2 ISA reference
// guide (docs/vendor/amd_rdna2_isa.pdf, "RDNA 2" Instruction Set Architecture, 30-November-2020) and states where
// the implementation departs from the guide's pseudo-code. An instruction without an entry is a translation error
// that names it: there is no default lowering.
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

#include "vi/gpu_xlat/decoder.h"
#include "vi/gpu_xlat/ir.h"

namespace vi::gpu_xlat::ir {

// SSA variables. Scalar operand codes 0..127 (ISA guide §5.2, p.32) name themselves (s0..s105, VCC_LO/HI
// 106/107, M0 124, EXEC_LO/HI 126/127); SCC is 128; v0..v255 are 256..511.
using Var = uint16_t;
inline constexpr Var kVarVccLo = 106;
inline constexpr Var kVarM0 = 124;
inline constexpr Var kVarExecLo = 126;
inline constexpr Var kVarScc = 128;
inline constexpr Var kVarVgpr0 = 256;
inline constexpr unsigned kVarCount = 512;
inline constexpr unsigned kSgprCount = 106;  // s0..s105 (ISA guide §3.6.2)

// What a semantics entry sees while lowering one machine instruction into the current block.
class Lowering {
 public:
  virtual ~Lowering() = default;
  virtual ValueId emit(Op op, Type type, std::initializer_list<ValueId> args, uint64_t imm = 0, uint32_t aux = 0) = 0;
  virtual ValueId read(Var v) = 0;
  virtual void write(Var v, ValueId value) = 0;
  // Condition of the conditional branch that ends the current block (true = branch taken).
  virtual void branch_if(ValueId cond) = 0;
  // Refuses the instruction; the first message is reported with the instruction's pc and name.
  virtual void fail(std::string message) = 0;
  virtual bool failed() const = 0;
  virtual const Kernel& kernel() const = 0;
};

struct Semantics {
  const char* name;      // AMD ISA XML instruction name (upper case), as decoder.h reports it
  const char* citation;  // "§12.7 VOP2 Instructions, p.134" (+ notes where the implementation differs)
  void (*lower)(Lowering& l, const Instruction& inst);
};

std::span<const Semantics> semantics_table();  // sorted by name
const Semantics* find_semantics(std::string_view name);

}  // namespace vi::gpu_xlat::ir
