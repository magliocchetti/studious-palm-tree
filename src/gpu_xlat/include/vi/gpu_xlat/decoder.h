#pragma once
// RDNA2 (gfx10.3) machine-code decoder, table-driven from AMD's ISA XML (see vi/gpu_xlat/isa.h).
//
//   auto r = vi::gpu_xlat::decode_one(bytes, pc);          // std::expected<Instruction, DecodeError>
//   auto s = vi::gpu_xlat::decode_stream(text_bytes, 0);   // whole .text, stops at the first invalid word
//   std::string line = vi::gpu_xlat::format(*r);           // llvm-objdump-like syntax, AMD mnemonics
//
// Contract: decode_one / decode_stream never throw and never read outside `code`; any word that matches no
// encoding, a truncated instruction or an operand value the XML does not define yields a DecodeError carrying
// the instruction's pc. Encodings are tried in XML Order priority; a literal dword is consumed exactly when the
// matching encoding variant has a LITERAL field (the XML selects that variant when a source field holds the
// literal-constant code 255).
//
// Mnemonics are the AMD XML names in lower case (no LLVM _e32/_e64/_sdwa/_dpp suffixes); operand syntax follows
// llvm-objdump for gfx1030. The forms used by the committed gfx1030 corpus are checked against llvm-objdump-18
// (test_decoder_corpus); other forms (DPP, MIMG, MUBUF/MTBUF, EXP, VINTRP, VOP3P modifiers, symbolic hwreg /
// sendmsg) are best-effort and marked "(unverified against llvm-objdump)" in format.cpp.
#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "vi/gpu_xlat/isa.h"

namespace vi::gpu_xlat {

enum class OperandKind : uint8_t {
  Sgpr,         // index = first SGPR, dwords = count
  Vgpr,         // index = first VGPR, dwords = count
  Special,      // index = encoded value (e.g. 106 VCC_LO, 124 M0, 125 NULL, 126 EXEC_LO), name = XML name
  InlineConst,  // index = encoded value (128..208, 240..248); imm = integer value, or IEEE f32 bits if float_const
  Literal,      // imm = the 32-bit literal dword
  Imm,          // imm = raw field value (SIMM16, waitcnt, hwreg, export target, ...)
  Label,        // imm = signed branch offset in dwords; target = pc + 4 + imm * 4
};

namespace opmod {
inline constexpr uint8_t Neg = 1u << 0;
inline constexpr uint8_t Abs = 1u << 1;
inline constexpr uint8_t Sext = 1u << 2;  // SDWA integer sign extension
}  // namespace opmod

struct Operand {
  OperandKind kind = OperandKind::Imm;
  uint16_t index = 0;
  uint8_t dwords = 1;
  int64_t imm = 0;
  bool input = false;
  bool output = false;
  bool implicit = false;      // XML IsImplicit: not encoded and not shown in assembly (M0, EXEC, memory)
  bool encoded = true;        // false: shown in assembly but not encoded (VOP2 carry vcc, VOPC e32 vcc)
  bool float_const = false;   // InlineConst holding IEEE f32 bits
  uint8_t mods = 0;           // opmod::*
  isa::OperandTypeId type = isa::OperandTypeId::None;
  isa::FieldId field = isa::FieldId::None;
  uint16_t size_bits = 0;     // XML <OperandSize>
  uint16_t format = 0;        // index into isa::Tables::data_formats (XML <DataFormatName>)
  const char* name = nullptr; // XML predefined name for Special / InlineConst (e.g. "VCC_LO", "0.5")
};

// Decoder-level instruction flags (inst_flag::* from the XML occupy the low 16 bits).
namespace decoded_flag {
inline constexpr uint32_t HasLiteral = 1u << 16;
}  // namespace decoded_flag

inline constexpr size_t kMaxOperands = 8;
inline constexpr size_t kMaxInstructionDwords = 5;  // MIMG NSA3 is 160 bits

struct Instruction {
  uint64_t pc = 0;
  uint8_t size = 0;            // bytes (4..20)
  uint16_t encoding = 0;       // index into isa::Tables::encodings
  isa::Family family = isa::Family::SOP1;
  isa::Variant variant = isa::Variant::Base;
  uint16_t opcode = 0;
  uint16_t op_id = 0;          // index into isa::Tables::instructions (stable within one table build)
  const char* name = "";       // XML name, upper case
  std::array<Operand, kMaxOperands> ops{};
  uint8_t nops = 0;
  uint32_t flags = 0;          // isa::inst_flag::* | decoded_flag::*
  std::array<uint32_t, kMaxInstructionDwords> words{};  // raw dwords; size / 4 are valid
};

struct DecodeOptions {
  bool wave32 = true;  // lane-mask operands (FMT_NUM_M64) are one SGPR in wave32, a pair in wave64
};

struct DecodeError {
  std::string message;
  uint64_t pc = 0;
};

bool tables_available();

// Decodes the instruction starting at code[0]; `pc` only labels it (and resolves branch targets).
std::expected<Instruction, DecodeError> decode_one(std::span<const uint8_t> code, uint64_t pc = 0,
                                                   const DecodeOptions& options = {});

// Decodes code[0..size) back to back. A trailing 1..3 byte remainder is an error (truncated instruction).
std::expected<std::vector<Instruction>, DecodeError> decode_stream(std::span<const uint8_t> code,
                                                                   uint64_t base_pc = 0,
                                                                   const DecodeOptions& options = {});

// Raw value of a microcode field of the decoded instruction (nullopt if its encoding has no such field).
std::optional<uint64_t> field_value(const Instruction& inst, isa::FieldId id);

// Branch target of a Label operand (pc + 4 + offset * 4, RDNA2 ISA guide, SOPP S_BRANCH / S_CBRANCH_*).
uint64_t branch_target(const Instruction& inst, const Operand& label);

// llvm-objdump-like text: "<mnemonic> <operands><modifiers>" without address or encoding comment.
std::string format(const Instruction& inst, const DecodeOptions& options = {});

const isa::Encoding* encoding_of(const Instruction& inst);

}  // namespace vi::gpu_xlat
