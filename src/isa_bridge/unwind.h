#pragma once
// Unwind data for trampolines (internal; see include/vi/isa_bridge/guest_module.h for the design).
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "vi/isa_bridge/eh_guard.h"
#include "vi/isa_bridge/guest_module.h"

namespace vi::isa_bridge::detail {

// UNWIND_CODE operation codes (Microsoft Learn, "x64 exception handling", struct UNWIND_CODE). A slot is
// CodeOffset | UnwindOp << 8 | OpInfo << 12.
enum UnwindOp : uint8_t {
  kPushNonvol = 0,
  kAllocLarge = 1,
  kAllocSmall = 2,
  kSetFpreg = 3,
  kSaveNonvol = 4,
  kSaveNonvolFar = 5,
  kSaveXmm128 = 8,
  kSaveXmm128Far = 9,
};

// Slots used by the code starting with `slot`, or 0 for an operation the bridge does not re-emit
// (UWOP_PUSH_MACHFRAME, the version-2 epilog codes, reserved values).
inline unsigned unwind_code_slots(uint16_t slot) {
  const unsigned op = (slot >> 8) & 0xF, info = slot >> 12;
  switch (op) {
    case kPushNonvol:
    case kAllocSmall:
    case kSetFpreg: return 1;
    case kAllocLarge: return info == 0 ? 2 : info == 1 ? 3 : 0;
    case kSaveNonvol:
    case kSaveXmm128: return 2;
    case kSaveNonvolFar:
    case kSaveXmm128Far: return 3;
    default: return 0;
  }
}

struct DepthRun {
  uint64_t begin = 0, end = 0;
  uint32_t depth = 0;  // RSP = guest RSP - depth for ControlPc in [begin, end), i.e. before that instruction runs
};

// Decodes trampoline code and splits it into runs of constant stack depth. The only RSP writers a trampoline may
// contain are its frame's `lea rsp,[rsp+d]` and `pushfq`/`popfq` (patcher.h STACK invariant); anything else, a
// negative depth or a depth other than 0 at the end is an error.
Result<std::vector<DepthRun>> depth_runs(std::span<const uint8_t> code, uint64_t address);

// The MXCSR window of an RCP/RSQRT replacement: `stmxcsr [rsp+m]; ldmxcsr [rip+temp]; ...; ldmxcsr [rsp+m]`
// (patcher.h MXCSR invariant). nullopt if the code has no such sequence.
Result<std::optional<MxcsrWindow>> mxcsr_window(std::span<const uint8_t> code, uint64_t address,
                                                const std::vector<DepthRun>& runs);

// UNWIND_INFO (version 1, no handler, SizeOfProlog 0) for a run of depth > 0 inside `guest` (nullptr: leaf
// function): UWOP_ALLOC(depth), then the guest's codes, every code at prolog offset 0 so all of them apply. Without
// a frame register the unwinder addresses saved registers from the current RSP, which is `depth` below the guest's,
// so UWOP_SAVE_NONVOL/UWOP_SAVE_XMM128 offsets are re-encoded + depth (the _FAR forms when the scaled field no
// longer fits). With a frame register the offsets are relative to it and stay as they are.
Result<std::vector<uint8_t>> frame_unwind_info(const UnwindEntry* guest, uint32_t depth);

}  // namespace vi::isa_bridge::detail
