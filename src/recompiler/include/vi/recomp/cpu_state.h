#pragma once
// CPU-state harness: runs a piece of machine code with a fully specified register state and captures the full
// register state it leaves behind. Used by the patch tests (vi/recomp/patcher.h) to compare a patched site with its
// reference model and to check what the replacement must NOT change (RFLAGS, MXCSR, RSP, untouched GPRs, YMM).
//
//   CpuState in{}, out{};
//   in.gpr[kRax] = ...; in.rflags = 0x2 | (random & kArithFlags); in.mxcsr = kMxcsrAllMasked | ...;
//   run_with_state(in, out, code);   // code: ordinary function entry point that ends with RET
//
// Semantics of vi_recomp_run_with_state (cpu_state_x64.asm, MASM):
// * Saves the host's non-volatile GPRs (RBX RBP RSI RDI R12-R15), XMM6-15 and MXCSR in a frame with full unwind
//   information, then pre-commits a 64 KiB harness stack directly BELOW that frame (top-down page probing, the way
//   __chkstk does). The harness stack is carved from the current thread's stack on purpose: the code's frames stay
//   inside the TEB stack limits, so an exception raised by the code unwinds through the harness's own unwind info
//   to a __try in the caller (a separately allocated stack would make RtlDispatchException reject the frame).
// * in.gpr[kRsp] is IGNORED. The code is entered by CALL with RSP = top - 8 (top is 16-byte aligned), exactly as
//   at a normal Win64 function entry; the 32-byte home area above the return address belongs to the harness frame.
//   out.gpr[kRsp] is reported RELATIVE to top: a balanced function that returns with RET reports 0.
// * Every other GPR, RFLAGS (via POPFQ), MXCSR (LDMXCSR) and all 16 YMM registers (256 bits) are loaded from `in`.
//   After the code returns, the same set is stored to `out` through RIP-relative globals (so the harness does not
//   depend on the RSP the code returns with), then CLD is executed and the host state is restored.
// * out.rflags is the full RFLAGS register: compare it under kArithFlags (| kDf) — IF and other system bits are
//   owned by the OS.
// * Single-threaded by design: the globals are process-wide. Never call it concurrently.
//
// Random-state constraints (design §b1_patcher (5)): RFLAGS may only carry CF PF AF ZF SF OF (kArithFlags) plus the
// always-one bit 1 — TF would single-step, AC enables alignment faults, DF breaks the Win64 ABI, ID is meaningless.
// MXCSR may carry RC, DAZ, FTZ and the sticky flags 0-5 with ALL exception masks set (kMxcsrRandomBits). Use
// sanitize_for_harness() to enforce both.
#include <cstddef>
#include <cstdint>

namespace vi::recomp {

enum GprIndex : uint8_t {  // x86 register-encoding order (= Zydis RAX..R15 order)
  kRax, kRcx, kRdx, kRbx, kRsp, kRbp, kRsi, kRdi, kR8, kR9, kR10, kR11, kR12, kR13, kR14, kR15
};

inline constexpr uint64_t kRflagsFixed1 = 0x2;     // bit 1 always reads as 1
inline constexpr uint64_t kArithFlags = 0x8D5;     // CF(0) PF(2) AF(4) ZF(6) SF(7) OF(11)
inline constexpr uint64_t kDf = 0x400;             // DF(10)
inline constexpr uint32_t kMxcsrAllMasked = 0x1F80;  // IM DM ZM OM UM PM (bits 7-12)
// RC (bits 13-14), FTZ (bit 15), DAZ (bit 6) and the sticky exception flags IE DE ZE OE UE PE (bits 0-5).
inline constexpr uint32_t kMxcsrRandomBits = 0xE07F;

struct alignas(32) CpuState {
  uint64_t gpr[16] = {};  // GprIndex order
  uint64_t rflags = 0;
  uint32_t mxcsr = 0;
  uint32_t reserved[5] = {};             // explicit padding: ymm starts 32-byte aligned at offset 160
  alignas(32) uint8_t ymm[16][32] = {};  // YMM0-15, little-endian lane order (bytes 0-15 = XMM)
};
// The assembly hard-codes these offsets (cpu_state_x64.asm CS_*).
static_assert(offsetof(CpuState, gpr) == 0);
static_assert(offsetof(CpuState, rflags) == 128);
static_assert(offsetof(CpuState, mxcsr) == 136);
static_assert(offsetof(CpuState, ymm) == 160);
static_assert(sizeof(CpuState) == 672);

inline void sanitize_for_harness(CpuState& s) {
  s.rflags = (s.rflags & kArithFlags) | kRflagsFixed1;
  s.mxcsr = (s.mxcsr & kMxcsrRandomBits) | kMxcsrAllMasked;
}

}  // namespace vi::recomp

extern "C" void vi_recomp_run_with_state(const vi::recomp::CpuState* in, vi::recomp::CpuState* out,
                                         const void* code);

namespace vi::recomp {

inline void run_with_state(const CpuState& in, CpuState& out, const void* code) {
  vi_recomp_run_with_state(&in, &out, code);
}

}  // namespace vi::recomp
