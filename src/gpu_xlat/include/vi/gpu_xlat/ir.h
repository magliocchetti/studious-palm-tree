#pragma once
// Track B2 IR (b2_ir): RDNA2 wave32 machine code lifted to a typed SSA control-flow graph.
//
//   auto co = vi::gpu_xlat::code_object::parse(bytes);
//   auto k  = vi::gpu_xlat::ir::translate(*co, co->kernels[0]);   // std::expected<Kernel, Error>
//   std::string text = vi::gpu_xlat::ir::print(*k);
//
// Execution model - the contract shared by the interpreter (vi/gpu_xlat/interp.h) and the HLSL backend:
//   * One IR function per kernel, run by a wave of 32 lanes with ONE program counter. The CFG is the machine CFG
//     (s_branch / s_cbranch_* / s_endpgm), so every branch is wave-uniform; divergence is explicit data flow through
//     EXEC, exactly as on the hardware ("Subvector Execution", RDNA2 ISA guide §4.2.1, p.27). Indirect control flow
//     (s_setpc_b64, s_swappc_b64, s_getpc_b64) is refused.
//   * Every value is conceptually per lane. A value is Uniform when all 32 lanes hold the same bits (scalar ALU and
//     scalar-memory results, lane masks, constants, ...); analyze_uniformity() computes the lattice.
//   * Machine registers (s0..s105, VCC, EXEC, M0, SCC, v0..v255) are variables, lowered to SSA while translating by
//     on-the-fly construction (Braun et al., "Simple and Efficient Construction of Static Single Assignment Form",
//     CC 2013). Registers are 32-bit; 64-bit operands are built with Pack64 / Trunc / Hi32.
//   * Every VALU write to a VGPR is an explicit Predicate(exec, new, old) (optimize() drops it when `old` is Undef:
//     inactive lanes then hold `new`, a valid choice for an undefined value); memory and cross-lane operations take
//     EXEC as an operand. All other operations are total and side-effect free, so they may run on every lane.
//   * Floating-point operations run under the kernel's float mode (KernelInfo: denormal modes, IEEE mode); the
//     rounding mode is always round-to-nearest-even (translate() refuses any other).
//   * B2 NaN rule. When FAdd, FSub, FMul (F32 and F16), Fma or FFloor produce a NaN, the result is the first NaN
//     operand (operand order) with its quiet bit set, or - when no operand is a NaN (inf - inf, 0 * inf, ...) - the
//     default NaN 0xFFC00000 (F16: 0xFE00). Sources: the RDNA2 ISA guide says IEEE mode makes float opcodes "quiet and
//     propagate signaling NaN inputs per IEEE 754-2008" (§3.5 Mode register, p.15), IEEE 754-2008 §6.2.3 wants the
//     payload of an input NaN without saying which, and the guide's functional examples give 0xFFC00000 / 0xFE00 for a
//     NaN made from non-NaN inputs (§12.8 V_LOG_F32 p.140, V_SQRT_F16 p.146). Which input wins when several are NaN,
//     and what IEEE mode off changes, the guide does not say: first-operand precedence (as in V_MIN_F32's
//     pseudo-code) and quieting in both modes are B2's choice, not verified on RDNA2 hardware. The rule makes NaN bits
//     deterministic and host-independent (fp16.h nan_result32 / nan_result16); the HLSL backend computes the same bits,
//     since D3D leaves NaN bit patterns open. FMin / FMax follow the ISA pseudo-code instead, FNeg / FAbs flip or
//     clear the sign bit, and the f16 <-> f32 conversions map NaN bits by the fixed rules of fp16.h.
#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "vi/gpu_xlat/code_object.h"

namespace vi::gpu_xlat::ir {

enum class Type : uint8_t {
  None,        // no value (stores, barriers, terminators)
  I1,          // per-lane predicate (SCC is an I1 variable)
  I32,
  I64,
  F32,
  F16,         // IEEE binary16 bits
  LaneMask32,  // 32-bit mask, bit L = lane L (EXEC, VCC, compare results); always uniform
};

enum class Uniformity : uint8_t { Uniform, Divergent };

using ValueId = uint32_t;
inline constexpr ValueId kNoValue = ~ValueId{0};

// Operand conventions. "x32" = I32 or LaneMask32 (both are 32 raw bits). Integer ops take operands of their
// result type unless stated otherwise.
enum class Op : uint8_t {
  // ---- values
  Undef,          // value of a register never written (any bits)
  Const,          // imm = the bits, zero-extended
  Input,          // aux = InputKind, imm = component: launch state (descriptor enable bits, ISA guide §3.12)
  Phi,            // args parallel to Block::preds
  // ---- integer (I32 / I64 / LaneMask32), wrapping
  Add, Sub, Mul,  // Mul = low half of the product
  MulHiU, MulHiS, // I32: high 32 bits of the unsigned / signed 64-bit product
  And, Or, Xor, Not,
  Shl, LShr, AShr,  // (x, count:I32); the count is taken modulo the bit width (low 5 or 6 bits)
  UMin, UMax, SMin, SMax,
  BfeU, BfeS,     // I32 (x, offset, width): bits [offset, offset+width) of x, zero- / sign-extended; offset and
                  // width use their low 5 bits; width 0 gives 0
  ICmp,           // (a, b) -> I1, aux = Cmp
  Select,         // (cond:I1, a, b) -> cond ? a : b
  ZExt, SExt,     // I1 / I32 -> wider integer
  Trunc,          // I64 -> I32 (bits 31:0)
  Hi32,           // I64 -> I32 (bits 63:32)
  Pack64,         // (lo:x32, hi:x32) -> I64
  Bitcast,        // x32 <-> F32; I32 -> F16 takes bits 15:0; F16 -> I32 zero-extends
  // ---- floating point (F32, F16 for FMul only), IEEE-754 round-to-nearest-even
  FAdd, FSub, FMul, Fma,
  FMin, FMax,     // ISA guide V_MIN_F32 / V_MAX_F32 pseudo-code (NaN, signed-zero and IEEE-mode rules)
  FFloor, FNeg, FAbs,
  CvtF32ToF16,    // F32 -> F16, nearest-even
  CvtF16ToF32,    // F16 -> F32, exact
  CvtU32ToF32,    // I32 (unsigned) -> F32, nearest-even
  // ---- lanes
  LaneBit,        // (mask:x32) -> I1: bit `lane` of mask
  Ballot,         // (cond:I1, exec:x32) -> LaneMask32: bit L = exec[L] && cond[L]
  ReadFirstLane,  // (x:I32, exec:x32) -> x of the lowest active lane, of lane 0 when exec == 0; Uniform
  Bpermute,       // (byte_index:I32, data:I32, exec:x32) -> data of lane (byte_index >> 2) & 31 when that lane
                  // is active, else 0 (ISA guide DS_BPERMUTE_B32, §12.13, p.206; wave32 per §10.4.4, p.96)
  Predicate,      // (exec:x32, new, old) -> new on active lanes, old elsewhere
  // ---- memory; aux = access size in bytes (1, 2 or 4); narrow loads zero-extend, narrow stores keep bits 7:0 /
  //      15:0. Addresses are byte addresses with all offsets already added.
  LoadScalar,     // (addr:I64) -> I32; uniform address, not predicated, bits 1:0 of addr ignored (ISA §7.2.1)
  LoadGlobal,     // (addr:I64, exec) -> I32
  StoreGlobal,    // (addr:I64, data:I32, exec)
  AtomicAddGlobal,// (addr:I64, data:I32, exec) -> I32 value before the add; 4-byte aligned
  LoadLds,        // (addr:I32, exec) -> I32; LDS byte address, 4-byte aligned
  StoreLds,       // (addr:I32, data:I32, exec)
  Barrier,        // s_barrier: every wave of the work-group that has not ended reaches it before any continues
  // ---- terminators (exactly one, last in Block::body)
  Br,             // succs[0]
  CondBr,         // (cond:I1, uniform) -> succs[0] when true, succs[1] when false
  End,            // s_endpgm
};

enum class Cmp : uint8_t { Eq, Ne, Ult, Ule, Ugt, Uge, Slt, Sle, Sgt, Sge };

// Input components. Initial SGPR/VGPR layout: ISA guide §3.12.2 (p.25) and AMDGPUUsage.rst@llvmorg-23.1.7
// "Initial Kernel Execution State"; gfx1030 work-item IDs are unpacked (one VGPR per dimension).
enum class InputKind : uint8_t {
  PrivateSegmentBuffer,  // imm = dword 0..3 (zero: scratch is not supported)
  KernargSegmentPtr,     // imm = 0 low / 1 high dword
  WorkgroupId,           // imm = dimension
  WorkitemId,            // imm = dimension (divergent)
  LaunchExec,            // EXEC at wave launch: the lanes that are work-items of the group
};

struct Inst {
  Op op = Op::Undef;
  Type type = Type::None;
  Uniformity uniformity = Uniformity::Divergent;
  uint32_t aux = 0;     // Cmp, InputKind or access size
  uint64_t imm = 0;     // Const bits, Input component
  uint64_t pc = 0;      // machine instruction it was lowered from (entry inputs: the kernel's first pc)
  uint32_t block = 0;   // block that holds it
  std::vector<ValueId> args;
};

struct Block {
  uint64_t pc = 0;       // first machine instruction
  uint64_t end_pc = 0;   // one past the last machine instruction
  std::vector<ValueId> phis;
  std::vector<ValueId> body;  // ends with exactly one terminator
  std::vector<uint32_t> succs;
  std::vector<uint32_t> preds;
};

struct KernelArgInfo {
  std::string name;
  std::string value_kind;  // metadata ".value_kind" ("global_buffer", "by_value", "hidden_*", ...)
  uint32_t offset = 0;
  uint32_t size = 0;
};

// Launch facts from the kernel descriptor (code_object.h) and NT_AMDGPU_METADATA. Bit layouts of COMPUTE_PGM_RSRC1/2:
// AMDGPUUsage.rst@llvmorg-23.1.7 tables "compute_pgm_rsrc1/2 for GFX6-GFX12".
struct KernelInfo {
  std::string name;
  uint64_t code_pc = 0;  // pc of the first instruction
  uint32_t wave_size = 32;
  uint32_t sgpr_count = 0;
  uint32_t vgpr_count = 0;
  uint32_t group_segment_fixed_size = 0;  // LDS bytes
  uint32_t private_segment_fixed_size = 0;
  uint32_t kernarg_size = 0;
  uint32_t max_flat_workgroup_size = 0;
  uint32_t user_sgpr_count = 0;           // RSRC2 USER_SGPR_COUNT (5:1)
  bool private_segment_buffer = false;    // user SGPRs, kernel_code_properties
  bool kernarg_segment_ptr = false;
  std::array<bool, 3> workgroup_id{};     // RSRC2 ENABLE_SGPR_WORKGROUP_ID_X/Y/Z (bits 7, 8, 9)
  uint32_t workitem_id_dims = 1;          // RSRC2 ENABLE_VGPR_WORKITEM_ID (12:11) + 1
  uint8_t denorm_mode_32 = 3;             // RSRC1 17:16 / 19:18: 0 flush src+dst, 1 flush dst, 2 flush src, 3 none
  uint8_t denorm_mode_16_64 = 3;
  bool ieee_mode = true;                  // RSRC1 bit 23
  bool dx10_clamp = true;                 // RSRC1 bit 21
  std::vector<KernelArgInfo> args;        // metadata order, hidden arguments included
};

struct Kernel {
  KernelInfo info;
  std::vector<Inst> insts;    // value arena: ValueId indexes it; instructions removed by passes stay unreferenced
  std::vector<Block> blocks;  // blocks[entry] has no predecessors; blocks are in machine-code order
  uint32_t entry = 0;
};

struct Error {
  std::string message;
  uint64_t pc = 0;
};

struct TranslateOptions {
  bool optimize = true;  // run optimize() (constant propagation, readfirstlane removal, DCE) after construction
};

// Launch facts, refusing what the IR does not model (wave64, scratch, dispatch/queue pointers, ...).
std::expected<KernelInfo, Error> kernel_info(const code_object::CodeObject& co, const code_object::Kernel& k);

// Decodes, builds the CFG, lowers every instruction through its semantics entry (vi/gpu_xlat/semantics.h) and
// constructs SSA. An instruction without semantics is an error naming it; nothing is ever translated by default.
std::expected<Kernel, Error> translate(const code_object::CodeObject& co, const code_object::Kernel& k,
                                       const TranslateOptions& options = {});

// Constant propagation and peepholes (Trunc/Hi32 of Pack64, trivial Predicate/Select), removal of ReadFirstLane on
// uniform values, dead-code elimination; recomputes uniformity. Never changes the CFG.
void optimize(Kernel& k);
void analyze_uniformity(Kernel& k);

// Structural checks: terminators, CFG edges, phi arity, operand arity and types, SSA dominance.
std::expected<void, std::string> verify(const Kernel& k);

std::string print(const Kernel& k);
const char* op_name(Op op);
const char* type_name(Type t);
bool is_terminator(Op op);
// Stores, atomics, global / LDS loads (they can fault), barriers, terminators. LoadScalar is pure: the hardware
// reports no memory violation for scalar data (ISA guide §3.11, p.22), so DCE drops unused (e.g. widened) ones.
bool has_side_effects(Op op);

}  // namespace vi::gpu_xlat::ir
