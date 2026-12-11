#pragma once
// x86-64 decoder wrapper on Zydis v4 (64-bit long mode, 64-bit stack) with Intel-syntax formatting.
// `Insn` is the compact record kept by CFG recovery / the compat scanner; `DecodedInsn` additionally
// carries the full Zydis instruction + operand structs for semantic consumers (jump tables, lifter, VEH).
#include <Zydis/Zydis.h>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"
#include "vi/recomp/image.h"

namespace vi::recomp {

enum class FlowKind : uint8_t {
  Other,         // falls through
  Call,          // direct call (target known)
  IndirectCall,  // call reg / call [mem]
  Ret,           // ret / iret / sysret
  Jmp,           // direct unconditional jump (target known)
  IndirectJmp,   // jmp reg / jmp [mem] / far jmp
  Jcc,           // conditional branch incl. jrcxz / loop (target known)
  Syscall,       // syscall / sysenter
  Int,           // int n / int3 / int1 / into
  Halt,          // hlt / ud0 / ud1 / ud2: never falls through
};
std::string_view to_string(FlowKind k);

struct Insn {
  uint64_t address = 0;
  uint8_t length = 0;
  std::array<uint8_t, ZYDIS_MAX_INSTRUCTION_LENGTH> bytes{};
  ZydisMnemonic mnemonic = ZYDIS_MNEMONIC_INVALID;
  ZydisISASet isa_set = ZYDIS_ISA_SET_INVALID;
  ZydisISAExt isa_ext = ZYDIS_ISA_EXT_INVALID;
  ZydisInstructionCategory category = ZYDIS_CATEGORY_INVALID;
  ZydisInstructionAttributes attributes = 0;
  FlowKind flow = FlowKind::Other;
  bool has_target = false;  // direct branch / call target
  uint64_t target = 0;
  bool has_mem_slot = false;  // absolute address of a RIP-relative / absolute memory operand (e.g. call [rip+X])
  uint64_t mem_slot = 0;
  uint8_t int_vector = 0;  // for INT n / INT3 (3) / INT1 (1)
  std::string text;        // Intel syntax (filled only when formatting was requested)

  uint64_t next() const { return address + length; }
  std::span<const uint8_t> byte_span() const { return {bytes.data(), length}; }
  std::string_view mnemonic_text() const;
  std::string_view isa_set_text() const;
  std::string_view isa_ext_text() const;
  std::string_view category_text() const;
  // True if this instruction ends a basic block (any control transfer except calls; non-returning traps).
  bool ends_block() const;
  // True if execution can continue at next() (conditional branches, calls, ordinary instructions).
  bool falls_through() const;
};

struct DecodedInsn {
  Insn insn;
  ZydisDecodedInstruction zi{};
  ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT]{};
};

class Decoder {
 public:
  Decoder();
  // Decodes one instruction from `code` located at guest address `address`. False on invalid/truncated
  // encodings (never reads beyond code.size()).
  bool decode(std::span<const uint8_t> code, uint64_t address, Insn& out, bool with_text = false) const;
  bool decode_full(std::span<const uint8_t> code, uint64_t address, DecodedInsn& out, bool with_text = false) const;
  // Decodes from an image at `address` (file-backed bytes only).
  bool decode_at(const Image& img, uint64_t address, DecodedInsn& out, bool with_text = false) const;
  std::string format(const DecodedInsn& d) const;

 private:
  void fill(const ZydisDecodedInstruction& zi, const ZydisDecodedOperand* ops, std::span<const uint8_t> code,
            uint64_t address, Insn& out) const;
  ZydisDecoder dec_{};
  ZydisFormatter fmt_{};
};

std::string bytes_hex(std::span<const uint8_t> b);  // "66 0f 78 c0 08 04"

// Linear disassembly of up to `count` instructions starting at `start` (stops at undecodable bytes or the
// end of file-backed bytes). Every Insn carries its Intel-syntax text.
std::vector<Insn> disassemble(const Image& img, uint64_t start, size_t count);
json::Value insn_to_json(const Insn& i);

// Zydis register helpers (64-bit mode).
int gpr_index(ZydisRegister r);   // 0..15 for any GPR (8/16/32/64-bit incl. AH..BH), -1 otherwise
bool is_high8(ZydisRegister r);   // AH, CH, DH, BH
unsigned reg_width(ZydisRegister r);  // bits (64-bit mode)

}  // namespace vi::recomp
