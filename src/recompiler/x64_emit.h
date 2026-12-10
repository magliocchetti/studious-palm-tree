#pragma once
// Internal x86-64 code emitter for the compatibility patcher (not installed; include/vi/recomp/patcher.h is the API).
//
// Every instruction is encoded by the Zydis encoder (ZydisEncoderEncodeInstructionAbsolute, Zydis/Encoder.h)
// from an explicit mnemonic + operand list, at its final runtime address, so RIP-relative data references are
// given as absolute addresses and no instruction bytes are hand-assembled here. Branches to labels and to absolute
// targets are always rel32 (fixed length): the planner sizes trampolines with a trial emission at the site's own
// address (patcher.cpp plan_patches) and the real emission must produce exactly the same length.
#include <Zydis/Zydis.h>

#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <vector>

#include "vi/recomp/decoder.h"
#include "vi/recomp/patcher.h"
#include "vi/recomp/result.h"

namespace vi::recomp::detail {

struct Operand {
  ZydisEncoderOperand op{};
};
Operand reg(ZydisRegister r);
Operand imm(uint64_t v);
// [base + index*scale + disp], `size` in bytes (ignored by the encoder for LEA).
Operand mem(ZydisRegister base, int64_t disp, uint16_t size, ZydisRegister index = ZYDIS_REGISTER_NONE,
            uint8_t scale = 0);
// RIP-relative reference to an absolute address (resolved by ZydisEncoderEncodeInstructionAbsolute).
Operand rip(uint64_t absolute, uint16_t size);

inline ZydisRegister xmm(unsigned i) { return static_cast<ZydisRegister>(ZYDIS_REGISTER_XMM0 + i); }
inline ZydisRegister ymm(unsigned i) { return static_cast<ZydisRegister>(ZYDIS_REGISTER_YMM0 + i); }

class Asm {
 public:
  using Label = int;
  explicit Asm(uint64_t runtime_base) : base_(runtime_base) {}

  uint64_t pc() const { return base_ + code_.size(); }
  uint32_t offset() const { return static_cast<uint32_t>(code_.size()); }
  bool ok() const { return error_.empty(); }
  const std::string& error() const { return error_; }
  const std::vector<uint8_t>& code() const { return code_; }

  void op(ZydisMnemonic m, std::initializer_list<Operand> ops);
  // Encodes a prepared request (absolute semantics: relative immediates/RIP displacements are absolute targets).
  void request(ZydisEncoderRequest& req, const char* what);
  void raw(std::span<const uint8_t> bytes);

  Label label();
  void bind(Label l);
  void jcc(ZydisMnemonic m, Label l);  // rel32
  void jmp(Label l);                   // rel32
  void jmp_abs(uint64_t target);       // rel32 to an absolute address
  // Resolves label fixups; false (with error()) on an unbound label.
  bool finish();

 private:
  void fail(std::string msg);
  struct Fixup {
    size_t at;  // offset of the rel32 field
    size_t end; // offset of the end of the branch instruction
    Label label;
  };
  uint64_t base_;
  std::vector<uint8_t> code_;
  std::vector<int64_t> labels_;  // bound offset or -1
  std::vector<Fixup> fixups_;
  std::string error_;
};

// Absolute addresses of the PatchData fields the replacements reference.
struct DataRefs {
  uint64_t ones = 0, temp_mxcsr = 0, tsc_aux = 0, tsc_host_base = 0, tsc_guest_base = 0, tsc_mult = 0,
           tsc_last_raw = 0, cpuid_count = 0, cpuid_table = 0;
  static DataRefs at(uint64_t data_base);
};

// Stack/flags layout of one replacement, offsets relative to the start of the Asm buffer.
struct StackLayout {
  uint32_t stack_bytes = 0;
  bool saves_flags = false;
  uint32_t alloc_begin = 0, alloc_end = 0, prolog_end = 0, epilog_begin = 0, epilog_end = 0;
};

// Emits the replacement for `site` (decoded at its original address `site_address`).
Result<StackLayout> emit_replacement(Asm& a, PatchKind kind, const DecodedInsn& site, uint64_t site_address,
                                     const DataRefs& d, bool red_zone);

// Same-length bytes for an InlineRewrite site.
Result<std::vector<uint8_t>> inline_rewrite_bytes(PatchKind kind, const DecodedInsn& site);

// Re-encodes a moved instruction for the address a.pc(); relative branches become rel32 to the same absolute
// target, RIP-relative operands keep their absolute address.
Result<void> emit_relocated(Asm& a, const DecodedInsn& insn, uint64_t original_address);

// True if emit_relocated can handle the instruction (it is re-encodable and position-independent once relocated).
bool relocatable(const DecodedInsn& insn, uint64_t original_address, std::string* why);

}  // namespace vi::recomp::detail
