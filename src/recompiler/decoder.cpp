#include "vi/recomp/decoder.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace vi::recomp {

std::string_view to_string(FlowKind k) {
  switch (k) {
    case FlowKind::Other: return "other";
    case FlowKind::Call: return "call";
    case FlowKind::IndirectCall: return "indirect_call";
    case FlowKind::Ret: return "ret";
    case FlowKind::Jmp: return "jmp";
    case FlowKind::IndirectJmp: return "indirect_jmp";
    case FlowKind::Jcc: return "jcc";
    case FlowKind::Syscall: return "syscall";
    case FlowKind::Int: return "int";
    case FlowKind::Halt: return "halt";
  }
  return "?";
}

std::string_view Insn::mnemonic_text() const {
  const char* s = ZydisMnemonicGetString(mnemonic);
  return s ? s : "invalid";
}
std::string_view Insn::isa_set_text() const {
  const char* s = ZydisISASetGetString(isa_set);
  return s ? s : "?";
}
std::string_view Insn::isa_ext_text() const {
  const char* s = ZydisISAExtGetString(isa_ext);
  return s ? s : "?";
}
std::string_view Insn::category_text() const {
  const char* s = ZydisCategoryGetString(category);
  return s ? s : "?";
}

// int3 (MSVC inter-function padding / breakpoints), int 0x29 (__fastfail) and int1 never return to
// the next instruction in compiled code; any other `int n` is treated as a call-like trap.
static bool is_noreturn_int(const Insn& i) {
  return i.flow == FlowKind::Int && (i.int_vector == 3 || i.int_vector == 0x29 || i.int_vector == 1);
}

bool Insn::ends_block() const {
  switch (flow) {
    case FlowKind::Ret:
    case FlowKind::Jmp:
    case FlowKind::IndirectJmp:
    case FlowKind::Jcc:
    case FlowKind::Halt: return true;
    case FlowKind::Int: return is_noreturn_int(*this);
    default: return false;
  }
}

bool Insn::falls_through() const {
  switch (flow) {
    case FlowKind::Ret:
    case FlowKind::Jmp:
    case FlowKind::IndirectJmp:
    case FlowKind::Halt: return false;
    case FlowKind::Int: return !is_noreturn_int(*this);
    default: return true;
  }
}

Decoder::Decoder() {
  ZydisDecoderInit(&dec_, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
  ZydisFormatterInit(&fmt_, ZYDIS_FORMATTER_STYLE_INTEL);
}

void Decoder::fill(const ZydisDecodedInstruction& zi, const ZydisDecodedOperand* ops, std::span<const uint8_t> code,
                   uint64_t address, Insn& out) const {
  out = Insn{};
  out.address = address;
  out.length = zi.length;
  std::memcpy(out.bytes.data(), code.data(), std::min<size_t>(zi.length, code.size()));
  out.mnemonic = zi.mnemonic;
  out.isa_set = zi.meta.isa_set;
  out.isa_ext = zi.meta.isa_ext;
  out.category = zi.meta.category;
  out.attributes = zi.attributes;

  // Absolute address of a RIP-relative or absolute memory operand (first one wins).
  for (uint8_t i = 0; i < zi.operand_count_visible; ++i) {
    const auto& op = ops[i];
    if (op.type != ZYDIS_OPERAND_TYPE_MEMORY || op.mem.type != ZYDIS_MEMOP_TYPE_MEM) continue;
    const bool rip = op.mem.base == ZYDIS_REGISTER_RIP;
    const bool abs = op.mem.base == ZYDIS_REGISTER_NONE && op.mem.index == ZYDIS_REGISTER_NONE;
    if (!rip && !abs) continue;
    ZyanU64 a = 0;
    if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&zi, &op, address, &a))) {
      out.has_mem_slot = true;
      out.mem_slot = a;
    }
    break;
  }

  auto direct_target = [&](FlowKind direct, FlowKind indirect) {
    const auto& op = ops[0];
    if (zi.operand_count_visible > 0 && op.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && op.imm.is_relative) {
      ZyanU64 a = 0;
      if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&zi, &op, address, &a))) {
        out.flow = direct;
        out.has_target = true;
        out.target = a;
        return;
      }
    }
    out.flow = indirect;
  };

  switch (zi.mnemonic) {
    case ZYDIS_MNEMONIC_HLT:
    case ZYDIS_MNEMONIC_UD0:
    case ZYDIS_MNEMONIC_UD1:
    case ZYDIS_MNEMONIC_UD2: out.flow = FlowKind::Halt; return;
    case ZYDIS_MNEMONIC_IRET:
    case ZYDIS_MNEMONIC_IRETD:
    case ZYDIS_MNEMONIC_IRETQ:
    case ZYDIS_MNEMONIC_SYSRET:
    case ZYDIS_MNEMONIC_SYSEXIT: out.flow = FlowKind::Ret; return;
    case ZYDIS_MNEMONIC_SYSCALL:
    case ZYDIS_MNEMONIC_SYSENTER: out.flow = FlowKind::Syscall; return;
    case ZYDIS_MNEMONIC_INT3: out.flow = FlowKind::Int; out.int_vector = 3; return;
    case ZYDIS_MNEMONIC_INT1: out.flow = FlowKind::Int; out.int_vector = 1; return;
    case ZYDIS_MNEMONIC_INTO: out.flow = FlowKind::Int; out.int_vector = 4; return;
    case ZYDIS_MNEMONIC_INT:
      out.flow = FlowKind::Int;
      if (zi.operand_count_visible > 0 && ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
        out.int_vector = static_cast<uint8_t>(ops[0].imm.value.u & 0xFF);
      return;
    default: break;
  }
  switch (zi.meta.category) {
    case ZYDIS_CATEGORY_CALL: direct_target(FlowKind::Call, FlowKind::IndirectCall); break;
    case ZYDIS_CATEGORY_RET: out.flow = FlowKind::Ret; break;
    case ZYDIS_CATEGORY_UNCOND_BR: direct_target(FlowKind::Jmp, FlowKind::IndirectJmp); break;
    case ZYDIS_CATEGORY_COND_BR:
      direct_target(FlowKind::Jcc, FlowKind::Jcc);
      break;
    case ZYDIS_CATEGORY_SYSCALL: out.flow = FlowKind::Syscall; break;
    case ZYDIS_CATEGORY_SYSRET: out.flow = FlowKind::Ret; break;
    case ZYDIS_CATEGORY_INTERRUPT: out.flow = FlowKind::Int; break;
    default: break;
  }
}

bool Decoder::decode(std::span<const uint8_t> code, uint64_t address, Insn& out, bool with_text) const {
  DecodedInsn d;
  if (!decode_full(code, address, d, with_text)) return false;
  out = std::move(d.insn);
  return true;
}

bool Decoder::decode_full(std::span<const uint8_t> code, uint64_t address, DecodedInsn& out, bool with_text) const {
  if (code.empty()) return false;
  if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec_, code.data(), code.size(), &out.zi, out.ops))) return false;
  fill(out.zi, out.ops, code, address, out.insn);
  if (with_text) out.insn.text = format(out);
  return true;
}

bool Decoder::decode_at(const Image& img, uint64_t address, DecodedInsn& out, bool with_text) const {
  auto bytes = img.file_bytes_at(address);
  if (bytes.empty()) return false;
  if (bytes.size() > ZYDIS_MAX_INSTRUCTION_LENGTH) bytes = bytes.first(ZYDIS_MAX_INSTRUCTION_LENGTH);
  return decode_full(bytes, address, out, with_text);
}

std::string Decoder::format(const DecodedInsn& d) const {
  char buf[256];
  if (!ZYAN_SUCCESS(ZydisFormatterFormatInstruction(&fmt_, &d.zi, d.ops, d.zi.operand_count_visible, buf, sizeof buf,
                                                    d.insn.address, nullptr)))
    return "<format error>";
  return buf;
}

std::string bytes_hex(std::span<const uint8_t> b) {
  std::string s;
  s.reserve(b.size() * 3);
  char tmp[4];
  for (size_t i = 0; i < b.size(); ++i) {
    std::snprintf(tmp, sizeof tmp, i ? " %02x" : "%02x", b[i]);
    s += tmp;
  }
  return s;
}

std::vector<Insn> disassemble(const Image& img, uint64_t start, size_t count) {
  Decoder dec;
  std::vector<Insn> out;
  uint64_t a = start;
  for (size_t n = 0; n < count; ++n) {
    DecodedInsn d;
    if (!dec.decode_at(img, a, d, true)) break;
    a = d.insn.next();
    out.push_back(std::move(d.insn));
  }
  return out;
}

json::Value insn_to_json(const Insn& i) {
  json::Value o = json::Value::object();
  o["address"] = hex_addr(i.address);
  o["length"] = static_cast<unsigned>(i.length);
  o["bytes"] = bytes_hex(i.byte_span());
  o["mnemonic_id"] = static_cast<unsigned>(i.mnemonic);
  o["mnemonic"] = std::string(i.mnemonic_text());
  if (!i.text.empty()) o["text"] = i.text;
  o["isa_set"] = std::string(i.isa_set_text());
  o["isa_ext"] = std::string(i.isa_ext_text());
  o["category"] = std::string(i.category_text());
  o["flow"] = std::string(to_string(i.flow));
  if (i.has_target) o["target"] = hex_addr(i.target);
  if (i.has_mem_slot) o["mem_abs"] = hex_addr(i.mem_slot);
  return o;
}

int gpr_index(ZydisRegister r) {
  const ZydisRegisterClass c = ZydisRegisterGetClass(r);
  if (c != ZYDIS_REGCLASS_GPR8 && c != ZYDIS_REGCLASS_GPR16 && c != ZYDIS_REGCLASS_GPR32 && c != ZYDIS_REGCLASS_GPR64)
    return -1;
  const ZydisRegister e = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, r);
  if (e < ZYDIS_REGISTER_RAX || e > ZYDIS_REGISTER_R15) return -1;
  return static_cast<int>(e - ZYDIS_REGISTER_RAX);
}

bool is_high8(ZydisRegister r) {
  return r == ZYDIS_REGISTER_AH || r == ZYDIS_REGISTER_CH || r == ZYDIS_REGISTER_DH || r == ZYDIS_REGISTER_BH;
}

unsigned reg_width(ZydisRegister r) { return ZydisRegisterGetWidth(ZYDIS_MACHINE_MODE_LONG_64, r); }

}  // namespace vi::recomp
