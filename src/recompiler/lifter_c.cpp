#include "vi/recomp/lifter_c.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <map>
#include <set>

#include "vi/recomp/decoder.h"

namespace vi::recomp {
namespace {

struct LiftError {
  std::string msg;
};

std::string hexu(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%llxull", static_cast<unsigned long long>(v));
  return b;
}
std::string hex_plain(uint64_t v) {
  char b[32];
  std::snprintf(b, sizeof b, "%llx", static_cast<unsigned long long>(v));
  return b;
}
std::string label(uint64_t a) { return "b_" + hex_plain(a); }
std::string fname(uint64_t a) { return "f_" + hex_plain(a); }
uint64_t width_mask(unsigned w) { return w >= 64 ? ~0ull : ((1ull << w) - 1); }

std::string c_string(std::string_view s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += static_cast<char>(c);
    } else if (c < 0x20 || c >= 0x7F) {
      char b[8];
      std::snprintf(b, sizeof b, "\\%03o", c);  // octal escapes never swallow following characters
      o += b;
    } else {
      o += static_cast<char>(c);
    }
  }
  return o + "\"";
}

// Text placed inside a `//` comment of the generated C++. Names come from the guest's export / symbol
// tables (untrusted input): a raw newline would terminate the comment and inject code into a translation
// unit that is compiled into a host executable, and a trailing backslash would splice the next line into
// the comment. Non-printable bytes and backslashes are replaced with '?'.
std::string comment_text(std::string_view s) {
  std::string o;
  o.reserve(s.size());
  for (unsigned char c : s) o += (c < 0x20 || c >= 0x7F || c == '\\') ? '?' : static_cast<char>(c);
  return o;
}

// Condition expression for Jcc / SETcc / CMOVcc (keyed by the condition suffix of the mnemonic).
std::string cond_expr(ZydisMnemonic m) {
  switch (m) {
    case ZYDIS_MNEMONIC_JO: case ZYDIS_MNEMONIC_SETO: case ZYDIS_MNEMONIC_CMOVO: return "cc_o(F)";
    case ZYDIS_MNEMONIC_JNO: case ZYDIS_MNEMONIC_SETNO: case ZYDIS_MNEMONIC_CMOVNO: return "!cc_o(F)";
    case ZYDIS_MNEMONIC_JB: case ZYDIS_MNEMONIC_SETB: case ZYDIS_MNEMONIC_CMOVB: return "cc_b(F)";
    case ZYDIS_MNEMONIC_JNB: case ZYDIS_MNEMONIC_SETNB: case ZYDIS_MNEMONIC_CMOVNB: return "!cc_b(F)";
    case ZYDIS_MNEMONIC_JZ: case ZYDIS_MNEMONIC_SETZ: case ZYDIS_MNEMONIC_CMOVZ: return "cc_z(F)";
    case ZYDIS_MNEMONIC_JNZ: case ZYDIS_MNEMONIC_SETNZ: case ZYDIS_MNEMONIC_CMOVNZ: return "!cc_z(F)";
    case ZYDIS_MNEMONIC_JBE: case ZYDIS_MNEMONIC_SETBE: case ZYDIS_MNEMONIC_CMOVBE: return "cc_be(F)";
    case ZYDIS_MNEMONIC_JNBE: case ZYDIS_MNEMONIC_SETNBE: case ZYDIS_MNEMONIC_CMOVNBE: return "!cc_be(F)";
    case ZYDIS_MNEMONIC_JS: case ZYDIS_MNEMONIC_SETS: case ZYDIS_MNEMONIC_CMOVS: return "cc_s(F)";
    case ZYDIS_MNEMONIC_JNS: case ZYDIS_MNEMONIC_SETNS: case ZYDIS_MNEMONIC_CMOVNS: return "!cc_s(F)";
    case ZYDIS_MNEMONIC_JP: case ZYDIS_MNEMONIC_SETP: case ZYDIS_MNEMONIC_CMOVP: return "cc_p(F)";
    case ZYDIS_MNEMONIC_JNP: case ZYDIS_MNEMONIC_SETNP: case ZYDIS_MNEMONIC_CMOVNP: return "!cc_p(F)";
    case ZYDIS_MNEMONIC_JL: case ZYDIS_MNEMONIC_SETL: case ZYDIS_MNEMONIC_CMOVL: return "cc_l(F)";
    case ZYDIS_MNEMONIC_JNL: case ZYDIS_MNEMONIC_SETNL: case ZYDIS_MNEMONIC_CMOVNL: return "!cc_l(F)";
    case ZYDIS_MNEMONIC_JLE: case ZYDIS_MNEMONIC_SETLE: case ZYDIS_MNEMONIC_CMOVLE: return "cc_le(F)";
    case ZYDIS_MNEMONIC_JNLE: case ZYDIS_MNEMONIC_SETNLE: case ZYDIS_MNEMONIC_CMOVNLE: return "!cc_le(F)";
    default: return {};
  }
}

class FunctionLifter {
 public:
  // `relocs`: sorted addresses of every load-time relocation of the image.
  FunctionLifter(const Image& img, const Decoder& dec, const Function& f, bool comments,
                 const std::vector<uint64_t>& relocs)
      : img_(img), dec_(dec), f_(f), comments_(comments), relocs_(relocs) {}

  bool run(std::string& out, std::string& err) {
    try {
      if (!f_.errors.empty()) throw LiftError{"CFG recovery reported errors: " + f_.errors.front()};
      if (!f_.unresolved_jumps.empty()) throw LiftError{"unresolved indirect jump at " + hex_addr(f_.unresolved_jumps.front())};
      if (!f_.unresolved_calls.empty()) throw LiftError{"indirect call at " + hex_addr(f_.unresolved_calls.front())};
      if (!f_.block_at(f_.entry)) throw LiftError{"entry block missing"};
      std::string o;
      o += "static void " + fname(f_.entry) + "(GuestCpu& c) {\n";
      o += "  uint64_t* const R = c.gpr;\n  Flags F;\n";
      // `ret` is lowered to a C++ return, which resumes the caller right after its `call`. That is only
      // faithful if the guest `ret` pops the very slot the caller pushed (standard call/ret pairing). Record
      // it at entry; every `ret` checks it and faults instead of silently diverging (e.g. `call $+5; pop r`).
      if (std::any_of(f_.blocks.begin(), f_.blocks.end(), [](const BasicBlock& b) { return b.term == Terminator::Ret; }))
        o += "  const uint64_t rsp0 = R[4], ra0 = ld<64>(R[4]);  // return-address slot pushed by the caller\n";
      o += "  goto " + label(f_.entry) + ";\n";
      for (const auto& b : f_.blocks) emit_block(b, o);
      o += "}\n";
      out = std::move(o);
      return true;
    } catch (const LiftError& e) {
      err = e.msg;
      return false;
    }
  }

  const std::vector<uint64_t>& callees() const { return callees_; }

 private:
  // ---- operand helpers ----
  std::string reg_read(ZydisRegister r) const {
    const int gi = gpr_index(r);
    if (gi < 0) throw LiftError{std::string("unsupported register ") + ZydisRegisterGetString(r)};
    const std::string R = "R[" + std::to_string(gi) + "]";
    if (is_high8(r)) return "((" + R + " >> 8) & 0xFFull)";
    switch (reg_width(r)) {
      case 8: return "(" + R + " & 0xFFull)";
      case 16: return "(" + R + " & 0xFFFFull)";
      case 32: return "(" + R + " & 0xFFFFFFFFull)";
      case 64: return R;
      default: throw LiftError{"unsupported register width"};
    }
  }
  std::string reg_write(ZydisRegister r, const std::string& v) const {
    const int gi = gpr_index(r);
    if (gi < 0) throw LiftError{std::string("unsupported register ") + ZydisRegisterGetString(r)};
    const std::string R = "R[" + std::to_string(gi) + "]";
    if (is_high8(r)) return "w8h(" + R + ", " + v + ");";
    switch (reg_width(r)) {
      case 8: return "w8l(" + R + ", " + v + ");";
      case 16: return "w16(" + R + ", " + v + ");";
      case 32: return "w32(" + R + ", " + v + ");";
      case 64: return R + " = " + v + ";";
      default: throw LiftError{"unsupported register width"};
    }
  }
  std::string address(const DecodedInsn& d, const ZydisDecodedOperand& op) const {
    if (op.mem.type != ZYDIS_MEMOP_TYPE_MEM && op.mem.type != ZYDIS_MEMOP_TYPE_AGEN)
      throw LiftError{"unsupported memory operand kind"};
    if (op.mem.segment == ZYDIS_REGISTER_FS || op.mem.segment == ZYDIS_REGISTER_GS)
      throw LiftError{"fs/gs-relative memory access (thread-local storage)"};
    if (d.zi.address_width != 64) throw LiftError{"non-64-bit address size"};
    if (op.mem.base == ZYDIS_REGISTER_RIP) {
      ZyanU64 a = 0;
      if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.zi, &op, d.insn.address, &a))) throw LiftError{"bad RIP-relative operand"};
      return "G(" + hexu(a) + ")";
    }
    if (op.mem.base == ZYDIS_REGISTER_NONE && op.mem.index == ZYDIS_REGISTER_NONE)
      throw LiftError{"absolute memory operand"};
    std::string e = "(";
    bool first = true;
    auto part = [&](const std::string& p) {
      if (!first) e += " + ";
      e += p;
      first = false;
    };
    if (op.mem.base != ZYDIS_REGISTER_NONE) {
      if (gpr_index(op.mem.base) < 0 || reg_width(op.mem.base) != 64) throw LiftError{"unsupported base register"};
      part("R[" + std::to_string(gpr_index(op.mem.base)) + "]");
    }
    if (op.mem.index != ZYDIS_REGISTER_NONE) {
      if (gpr_index(op.mem.index) < 0 || reg_width(op.mem.index) != 64) throw LiftError{"unsupported index register"};
      part("R[" + std::to_string(gpr_index(op.mem.index)) + "] * " + std::to_string(op.mem.scale));
    }
    if (op.mem.disp.has_displacement && op.mem.disp.value != 0) part(hexu(static_cast<uint64_t>(op.mem.disp.value)));
    if (first) e += "0";
    return e + ")";
  }
  static unsigned checked_width(unsigned w) {
    if (w != 8 && w != 16 && w != 32 && w != 64) throw LiftError{"unsupported operand size " + std::to_string(w)};
    return w;
  }
  // Value of an operand (zero-extended to 64 bits). Memory operands read through `ea` (declared by prelude).
  std::string src(const ZydisDecodedOperand& op, unsigned w) const {
    switch (op.type) {
      case ZYDIS_OPERAND_TYPE_REGISTER: return reg_read(op.reg.value);
      case ZYDIS_OPERAND_TYPE_MEMORY: return "ld<" + std::to_string(checked_width(op.size)) + ">(ea)";
      case ZYDIS_OPERAND_TYPE_IMMEDIATE: return hexu(op.imm.value.u & width_mask(w));
      default: throw LiftError{"unsupported operand type"};
    }
  }
  std::string dst_write(const ZydisDecodedOperand& op, const std::string& v) const {
    if (op.type == ZYDIS_OPERAND_TYPE_REGISTER) return reg_write(op.reg.value, v);
    if (op.type == ZYDIS_OPERAND_TYPE_MEMORY) return "st<" + std::to_string(checked_width(op.size)) + ">(ea, " + v + ");";
    throw LiftError{"unsupported destination operand"};
  }
  static int explicit_count(const DecodedInsn& d) {
    int n = 0;
    for (uint8_t i = 0; i < d.zi.operand_count; ++i)
      if (d.ops[i].visibility == ZYDIS_OPERAND_VISIBILITY_EXPLICIT) ++n;
    return n;
  }

  // Declares `ea` for the (single) explicit memory operand, if any.
  std::string prelude(const DecodedInsn& d) const {
    for (uint8_t i = 0; i < d.zi.operand_count; ++i) {
      const auto& op = d.ops[i];
      if (op.visibility == ZYDIS_OPERAND_VISIBILITY_EXPLICIT && op.type == ZYDIS_OPERAND_TYPE_MEMORY &&
          op.mem.type == ZYDIS_MEMOP_TYPE_MEM)
        return "const uint64_t ea = " + address(d, op) + "; ";
    }
    return {};
  }

  void lift_insn(const DecodedInsn& d, std::string& o) {
    const auto& zi = d.zi;
    const auto* op = d.ops;
    const ZydisMnemonic m = zi.mnemonic;
    const uint64_t at = d.insn.address;
    if (zi.attributes & ZYDIS_ATTRIB_HAS_LOCK) throw LiftError{"LOCK-prefixed (atomic) instruction"};
    std::string s;  // statement body
    const unsigned W = zi.operand_width;
    auto W0 = [&] { return checked_width(op[0].size); };
    auto alu = [&](const char* fn, bool write) {
      const unsigned w = W0();
      s = prelude(d);
      const std::string a = src(op[0], w), b = src(op[1], w);
      s += std::string("const uint64_t r = ") + fn + "<" + std::to_string(w) + ">(F, " + a + ", " + b + "); ";
      if (write) s += dst_write(op[0], "r");
    };
    auto unary = [&](const char* fn) {
      const unsigned w = W0();
      s = prelude(d);
      s += std::string("const uint64_t r = ") + fn + "<" + std::to_string(w) + ">(F, " + src(op[0], w) + "); ";
      s += dst_write(op[0], "r");
    };
    const std::string cc = cond_expr(m);
    switch (m) {
      case ZYDIS_MNEMONIC_MOV: {
        const unsigned w = W0();
        s = prelude(d) + dst_write(op[0], src(op[1], w));
        break;
      }
      case ZYDIS_MNEMONIC_MOVZX:
        W0();
        s = prelude(d) + dst_write(op[0], src(op[1], checked_width(op[1].size)));
        break;
      case ZYDIS_MNEMONIC_MOVSX:
      case ZYDIS_MNEMONIC_MOVSXD: {
        W0();
        const unsigned sw = checked_width(op[1].size);
        s = prelude(d) + dst_write(op[0], "static_cast<uint64_t>(sext<" + std::to_string(sw) + ">(" + src(op[1], sw) + "))");
        break;
      }
      case ZYDIS_MNEMONIC_LEA:
        W0();
        s = dst_write(op[0], address(d, op[1]));
        break;
      case ZYDIS_MNEMONIC_ADD: alu("add", true); break;
      case ZYDIS_MNEMONIC_ADC: alu("adc", true); break;
      case ZYDIS_MNEMONIC_SUB: alu("sub", true); break;
      case ZYDIS_MNEMONIC_SBB: alu("sbb", true); break;
      case ZYDIS_MNEMONIC_AND: alu("and_", true); break;
      case ZYDIS_MNEMONIC_OR: alu("or_", true); break;
      case ZYDIS_MNEMONIC_XOR: alu("xor_", true); break;
      case ZYDIS_MNEMONIC_CMP: alu("sub", false); break;
      case ZYDIS_MNEMONIC_TEST: alu("and_", false); break;
      case ZYDIS_MNEMONIC_INC: unary("inc"); break;
      case ZYDIS_MNEMONIC_DEC: unary("dec"); break;
      case ZYDIS_MNEMONIC_NEG: unary("neg"); break;
      case ZYDIS_MNEMONIC_NOT: {
        const unsigned w = W0();
        s = prelude(d) + dst_write(op[0], "~" + src(op[0], w));
        break;
      }
      case ZYDIS_MNEMONIC_SHL:
      case ZYDIS_MNEMONIC_SHR:
      case ZYDIS_MNEMONIC_SAR:
      case ZYDIS_MNEMONIC_ROL:
      case ZYDIS_MNEMONIC_ROR: {
        const unsigned w = W0();
        const char* fn = m == ZYDIS_MNEMONIC_SHL ? "shl" : m == ZYDIS_MNEMONIC_SHR ? "shr" : m == ZYDIS_MNEMONIC_SAR ? "sar"
                       : m == ZYDIS_MNEMONIC_ROL ? "rol" : "ror";
        std::string count;
        if (op[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) count = hexu(op[1].imm.value.u & 0xFF);
        else if (op[1].type == ZYDIS_OPERAND_TYPE_REGISTER && op[1].reg.value == ZYDIS_REGISTER_CL) count = "(R[1] & 0xFFull)";
        else throw LiftError{"unsupported shift count operand"};
        s = prelude(d) + "const uint64_t r = " + fn + "<" + std::to_string(w) + ">(F, " + src(op[0], w) + ", " + count + "); " +
            dst_write(op[0], "r");
        break;
      }
      case ZYDIS_MNEMONIC_IMUL: {
        const int n = explicit_count(d);
        const unsigned w = W0();
        s = prelude(d);
        if (n == 1) s += "imul1<" + std::to_string(w) + ">(F, c, " + src(op[0], w) + ");";
        else if (n == 2)
          s += "const uint64_t r = imul_trunc<" + std::to_string(w) + ">(F, " + src(op[0], w) + ", " + src(op[1], w) + "); " +
               dst_write(op[0], "r");
        else if (n == 3)
          s += "const uint64_t r = imul_trunc<" + std::to_string(w) + ">(F, " + src(op[1], w) + ", " + src(op[2], w) + "); " +
               dst_write(op[0], "r");
        else throw LiftError{"unexpected IMUL form"};
        break;
      }
      case ZYDIS_MNEMONIC_MUL: {
        const unsigned w = W0();
        s = prelude(d) + "mul1<" + std::to_string(w) + ">(F, c, " + src(op[0], w) + ");";
        break;
      }
      case ZYDIS_MNEMONIC_DIV:
      case ZYDIS_MNEMONIC_IDIV: {
        const unsigned w = W0();
        s = prelude(d) + (m == ZYDIS_MNEMONIC_DIV ? "div1<" : "idiv1<") + std::to_string(w) + ">(c, " + src(op[0], w) + ", " +
            hexu(at) + ");";
        break;
      }
      case ZYDIS_MNEMONIC_CBW: s = "w16(R[0], static_cast<uint64_t>(sext<8>(R[0])));"; break;
      case ZYDIS_MNEMONIC_CWDE: s = "w32(R[0], static_cast<uint64_t>(sext<16>(R[0])));"; break;
      case ZYDIS_MNEMONIC_CDQE: s = "R[0] = static_cast<uint64_t>(sext<32>(R[0]));"; break;
      case ZYDIS_MNEMONIC_CWD: s = "w16(R[2], (R[0] & 0x8000ull) ? 0xFFFFull : 0ull);"; break;
      case ZYDIS_MNEMONIC_CDQ: s = "w32(R[2], (R[0] & 0x80000000ull) ? 0xFFFFFFFFull : 0ull);"; break;
      case ZYDIS_MNEMONIC_CQO: s = "R[2] = (R[0] >> 63) ? ~0ull : 0ull;"; break;
      case ZYDIS_MNEMONIC_PUSH: {
        if (W != 64) throw LiftError{"non-64-bit push"};
        s = prelude(d) + "const uint64_t v = " + src(op[0], 64) + "; R[4] -= 8; st<64>(R[4], v);";
        break;
      }
      case ZYDIS_MNEMONIC_POP: {
        if (W != 64 || op[0].type != ZYDIS_OPERAND_TYPE_REGISTER || gpr_index(op[0].reg.value) == 4)
          throw LiftError{"unsupported pop form"};
        s = "const uint64_t v = ld<64>(R[4]); R[4] += 8; " + reg_write(op[0].reg.value, "v");
        break;
      }
      case ZYDIS_MNEMONIC_LEAVE:
        if (W != 64) throw LiftError{"non-64-bit leave"};
        s = "R[4] = R[5]; R[5] = ld<64>(R[4]); R[4] += 8;";
        break;
      case ZYDIS_MNEMONIC_XCHG: {
        if (op[0].type != ZYDIS_OPERAND_TYPE_REGISTER || op[1].type != ZYDIS_OPERAND_TYPE_REGISTER)
          throw LiftError{"xchg with memory (implicitly locked) not supported"};
        const unsigned w = W0();
        s = "const uint64_t a = " + src(op[0], w) + ", b = " + src(op[1], w) + "; " + reg_write(op[0].reg.value, "b") + " " +
            reg_write(op[1].reg.value, "a");
        break;
      }
      case ZYDIS_MNEMONIC_NOP:
      case ZYDIS_MNEMONIC_ENDBR64:
      case ZYDIS_MNEMONIC_PAUSE:
      case ZYDIS_MNEMONIC_PREFETCHT0:
      case ZYDIS_MNEMONIC_PREFETCHT1:
      case ZYDIS_MNEMONIC_PREFETCHT2:
      case ZYDIS_MNEMONIC_PREFETCHNTA:
      case ZYDIS_MNEMONIC_PREFETCHW:
      case ZYDIS_MNEMONIC_CLD:  // DF is clear at every ABI boundary; STD is rejected below
        s = "/* no-op */";
        break;
      case ZYDIS_MNEMONIC_CLC: s = "F.cf = false;"; break;
      case ZYDIS_MNEMONIC_STC: s = "F.cf = true;"; break;
      case ZYDIS_MNEMONIC_CMC: s = "F.cf = !F.cf;"; break;
      case ZYDIS_MNEMONIC_BT: {
        const unsigned w = W0();
        if (op[0].type == ZYDIS_OPERAND_TYPE_MEMORY && op[1].type != ZYDIS_OPERAND_TYPE_IMMEDIATE)
          throw LiftError{"bt mem, reg (bit-string addressing) not supported"};
        s = prelude(d) + "bt<" + std::to_string(w) + ">(F, " + src(op[0], w) + ", " + src(op[1], w) + ");";
        break;
      }
      case ZYDIS_MNEMONIC_BTS:
      case ZYDIS_MNEMONIC_BTR:
      case ZYDIS_MNEMONIC_BTC: {
        const unsigned w = W0();
        if (op[0].type == ZYDIS_OPERAND_TYPE_MEMORY && op[1].type != ZYDIS_OPERAND_TYPE_IMMEDIATE)
          throw LiftError{"bts/btr/btc mem, reg (bit-string addressing) not supported"};
        const char* fn = m == ZYDIS_MNEMONIC_BTS ? "bts" : m == ZYDIS_MNEMONIC_BTR ? "btr" : "btc";
        s = prelude(d) + "const uint64_t r = " + fn + "<" + std::to_string(w) + ">(F, " + src(op[0], w) + ", " +
            src(op[1], w) + "); " + dst_write(op[0], "r");
        break;
      }
      case ZYDIS_MNEMONIC_BSF:
      case ZYDIS_MNEMONIC_BSR: {
        const unsigned w = W0();
        const std::string idx = m == ZYDIS_MNEMONIC_BSF ? "static_cast<uint64_t>(std::countr_zero(s))"
                                                        : "static_cast<uint64_t>(63 - std::countl_zero(s))";
        s = prelude(d) + "const uint64_t s = " + src(op[1], w) + "; if (s == 0) { F.zf = true; } else { F.zf = false; " +
            dst_write(op[0], idx) + " }";
        break;
      }
      case ZYDIS_MNEMONIC_BSWAP: {
        const unsigned w = W0();
        const int gi = gpr_index(op[0].reg.value);
        if (gi < 0) throw LiftError{"bswap operand"};
        const std::string R = "R[" + std::to_string(gi) + "]";
        if (w == 32) s = "w32(" + R + ", _byteswap_ulong(static_cast<unsigned long>(" + R + ")));";
        else if (w == 64) s = R + " = _byteswap_uint64(" + R + ");";
        else throw LiftError{"16-bit bswap (undefined)"};
        break;
      }
      case ZYDIS_MNEMONIC_STOSB:
      case ZYDIS_MNEMONIC_STOSW:
      case ZYDIS_MNEMONIC_STOSD:
      case ZYDIS_MNEMONIC_STOSQ:
      case ZYDIS_MNEMONIC_MOVSB:
      case ZYDIS_MNEMONIC_MOVSW:
      case ZYDIS_MNEMONIC_MOVSD:
      case ZYDIS_MNEMONIC_MOVSQ: {
        if (zi.meta.category != ZYDIS_CATEGORY_STRINGOP) throw LiftError{"SSE instruction (not supported)"};
        if (zi.address_width != 64) throw LiftError{"string op with non-64-bit address size"};
        if (zi.attributes & (ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS)) throw LiftError{"fs/gs string op"};
        const bool stos = m == ZYDIS_MNEMONIC_STOSB || m == ZYDIS_MNEMONIC_STOSW || m == ZYDIS_MNEMONIC_STOSD ||
                          m == ZYDIS_MNEMONIC_STOSQ;
        const unsigned w = (m == ZYDIS_MNEMONIC_STOSB || m == ZYDIS_MNEMONIC_MOVSB)   ? 8
                           : (m == ZYDIS_MNEMONIC_STOSW || m == ZYDIS_MNEMONIC_MOVSW) ? 16
                           : (m == ZYDIS_MNEMONIC_STOSD || m == ZYDIS_MNEMONIC_MOVSD) ? 32
                                                                                      : 64;
        const std::string ws = std::to_string(w), step = std::to_string(w / 8);
        const std::string one = stos ? "st<" + ws + ">(R[7], R[0]); R[7] += " + step + ";"
                                     : "st<" + ws + ">(R[7], ld<" + ws + ">(R[6])); R[6] += " + step + "; R[7] += " + step + ";";
        if (zi.attributes & ZYDIS_ATTRIB_HAS_REP) s = "while (R[1] != 0) { " + one + " R[1] -= 1; }";
        else if (zi.attributes & (ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE)) throw LiftError{"repe/repne string op"};
        else s = one;
        break;
      }
      case ZYDIS_MNEMONIC_INT3: s = "fault(\"int3 reached\", " + hexu(at) + ");"; break;
      case ZYDIS_MNEMONIC_UD2: s = "fault(\"ud2 reached\", " + hexu(at) + ");"; break;
      case ZYDIS_MNEMONIC_HLT: s = "fault(\"hlt reached\", " + hexu(at) + ");"; break;
      case ZYDIS_MNEMONIC_CALL: {
        if (!d.insn.has_target) throw LiftError{"indirect call"};
        const uint64_t t = d.insn.target;
        callees_.push_back(t);
        s = "R[4] -= 8; st<64>(R[4], G(" + hexu(d.insn.next()) + ")); " + fname(t) + "(c);";
        break;
      }
      default:
        if (!cc.empty() && zi.meta.category == ZYDIS_CATEGORY_CMOV) {
          const unsigned w = W0();
          s = prelude(d) + "const uint64_t v = " + src(op[1], w) + "; " + dst_write(op[0], "(" + cc + " ? v : " + src(op[0], w) + ")");
          break;
        }
        if (!cc.empty() && zi.meta.category == ZYDIS_CATEGORY_SETCC) {
          s = prelude(d) + dst_write(op[0], "(" + cc + " ? 1ull : 0ull)");
          break;
        }
        throw LiftError{"unsupported instruction '" + dec_.format(d) + "' at " + hex_addr(at)};
    }
    o += "    { " + s + " }\n";
  }

  // True if a relocation patches any byte of [a, a+len). A relocation rewrites at most 8 bytes starting at
  // its address, so candidates start in [a-7, a+len).
  bool has_relocation(uint64_t a, unsigned len) const {
    auto it = std::lower_bound(relocs_.begin(), relocs_.end(), a >= 7 ? a - 7 : 0);
    return it != relocs_.end() && *it < a + len;
  }

  const BasicBlock* target_block(uint64_t a, uint64_t from) const {
    const BasicBlock* b = f_.block_at(a);
    if (!b) throw LiftError{"branch at " + hex_addr(from) + " targets " + hex_addr(a) + " which is not a block start"};
    return b;
  }

  void emit_block(const BasicBlock& b, std::string& o) {
    o += label(b.start) + ":\n";
    const size_t n = b.insns.size();
    for (size_t i = 0; i < n; ++i) {
      DecodedInsn d;
      if (!dec_.decode_at(img_, b.insns[i].address, d, comments_)) throw LiftError{"re-decode failed at " + hex_addr(b.insns[i].address)};
      // The lifter reads immediates / displacements from the file, i.e. at the preferred base. Bytes the
      // loader patches (e.g. `mov r64, imm64` holding an absolute VA with a DIR64 base relocation) would
      // keep the preferred-base value in the lifted code while the native code sees the rebased one.
      // Only RIP-relative addresses are rebased (G()), so such instructions are rejected.
      if (has_relocation(d.insn.address, d.insn.length))
        throw LiftError{"instruction at " + hex_addr(d.insn.address) +
                        " contains a load-time relocation (absolute address rebased by the loader); not supported"};
      if (comments_) o += "    // " + hex_addr(d.insn.address) + ": " + comment_text(d.insn.text) + "\n";
      const bool last = i + 1 == n;
      const FlowKind fk = d.insn.flow;
      const bool transfer = last && (fk == FlowKind::Jcc || fk == FlowKind::Jmp || fk == FlowKind::IndirectJmp ||
                                     fk == FlowKind::Ret);
      if (!transfer) {
        if (fk == FlowKind::IndirectCall) throw LiftError{"indirect call at " + hex_addr(d.insn.address)};
        if (fk == FlowKind::Syscall) throw LiftError{"system call at " + hex_addr(d.insn.address)};
        if (fk == FlowKind::Int && d.zi.mnemonic != ZYDIS_MNEMONIC_INT3)
          throw LiftError{"software interrupt at " + hex_addr(d.insn.address)};
        if (fk != FlowKind::Other && fk != FlowKind::Call && fk != FlowKind::Halt && fk != FlowKind::Int)
          throw LiftError{"control transfer in the middle of a block at " + hex_addr(d.insn.address)};
        lift_insn(d, o);
        if (!last) continue;
      }
      // ---- block terminator ----
      switch (b.term) {
        case Terminator::Fallthrough:
          target_block(b.end, d.insn.address);
          o += "    goto " + label(b.end) + ";\n";
          break;
        case Terminator::Jcc: {
          std::string cc;
          if (d.zi.mnemonic == ZYDIS_MNEMONIC_JRCXZ) cc = "R[1] == 0";
          else if (d.zi.mnemonic == ZYDIS_MNEMONIC_JECXZ) cc = "(R[1] & 0xFFFFFFFFull) == 0";
          else cc = cond_expr(d.zi.mnemonic);
          if (cc.empty()) throw LiftError{"unsupported conditional branch '" + dec_.format(d) + "'"};
          target_block(d.insn.target, d.insn.address);
          target_block(d.insn.next(), d.insn.address);
          o += "    if (" + cc + ") goto " + label(d.insn.target) + ";\n    goto " + label(d.insn.next()) + ";\n";
          break;
        }
        case Terminator::Jmp:
          target_block(d.insn.target, d.insn.address);
          o += "    goto " + label(d.insn.target) + ";\n";
          break;
        case Terminator::TailCall:
          callees_.push_back(d.insn.target);
          o += "    " + fname(d.insn.target) + "(c);  // tail call\n    return;\n";
          break;
        case Terminator::Ret: {
          if (d.zi.mnemonic != ZYDIS_MNEMONIC_RET) throw LiftError{"unsupported return '" + dec_.format(d) + "'"};
          // Zydis has no RETF mnemonic: far returns are RET with branch_type FAR (they also pop CS). A 66h
          // operand-size prefix makes `ret` pop 16 bits on AMD (the guest) but is ignored by Intel / Zydis'
          // default decoding. Neither may be lowered as a plain near return.
          if (d.zi.meta.branch_type == ZYDIS_BRANCH_TYPE_FAR) throw LiftError{"far return '" + dec_.format(d) + "' at " + hex_addr(d.insn.address)};
          if (d.zi.attributes & ZYDIS_ATTRIB_HAS_OPERANDSIZE)
            throw LiftError{"operand-size-prefixed return at " + hex_addr(d.insn.address) + " (16-bit on AMD)"};
          uint64_t extra = 0;
          for (uint8_t k = 0; k < d.zi.operand_count; ++k)
            if (d.ops[k].visibility == ZYDIS_OPERAND_VISIBILITY_EXPLICIT && d.ops[k].type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
              extra = d.ops[k].imm.value.u & 0xFFFF;
          o += "    if (R[4] != rsp0 || ld<64>(R[4]) != ra0) fault(\"ret does not pop the caller's return address\", " +
               hexu(d.insn.address) + ");\n";
          o += "    R[4] += " + std::to_string(8 + extra) + ";\n    return;\n";
          break;
        }
        case Terminator::JumpTable: {
          const JumpTable* jt = f_.jump_table_at(d.insn.address);
          if (!jt || d.ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER) throw LiftError{"jump table site without register target"};
          const std::string t = reg_read(d.ops[0].reg.value);
          std::set<uint64_t> uniq(jt->targets.begin(), jt->targets.end());
          o += "    switch (" + t + " - g_delta) {\n";
          for (uint64_t tg : uniq) {
            target_block(tg, d.insn.address);
            o += "      case " + hexu(tg) + ": goto " + label(tg) + ";\n";
          }
          o += "      default: fault(\"jump target outside the resolved jump table\", " + hexu(d.insn.address) + ");\n    }\n";
          break;
        }
        case Terminator::Halt:
        case Terminator::Trap:
          break;  // the instruction itself was lifted as a fault
        case Terminator::IndirectJmp: throw LiftError{"unresolved indirect jump at " + hex_addr(d.insn.address)};
        case Terminator::ImportJmp: throw LiftError{"jump through import slot at " + hex_addr(d.insn.address)};
        case Terminator::DecodeError: throw LiftError{"decode error after " + hex_addr(d.insn.address)};
      }
    }
  }

  const Image& img_;
  const Decoder& dec_;
  const Function& f_;
  bool comments_;
  const std::vector<uint64_t>& relocs_;
  std::vector<uint64_t> callees_;
};

}  // namespace

Result<LiftResult> lift_functions(const Image& img, const Program& prog, const std::vector<LiftRoot>& roots,
                                  const LiftOptions& opt) {
  Decoder dec;
  std::vector<uint64_t> order;
  std::set<uint64_t> seen;
  std::deque<uint64_t> q;
  std::map<uint64_t, std::string> names;
  std::set<uint64_t> root_set;
  for (const auto& r : roots) {
    if (!prog.function_at(r.addr)) return make_error("root '" + r.name + "' (" + hex_addr(r.addr) + ") is not a recovered function");
    names[r.addr] = r.name;
    root_set.insert(r.addr);
    if (seen.insert(r.addr).second) q.push_back(r.addr);
  }
  // PE IMAGE_REL_BASED_ABSOLUTE (padding, already dropped by the parser) and ELF R_X86_64_NONE are both
  // type 0 and patch nothing.
  std::vector<uint64_t> relocs;
  relocs.reserve(img.relocations.size());
  for (const auto& r : img.relocations)
    if (r.type != 0) relocs.push_back(r.addr);
  std::sort(relocs.begin(), relocs.end());
  relocs.erase(std::unique(relocs.begin(), relocs.end()), relocs.end());
  std::map<uint64_t, LiftedFunctionReport> reps;
  std::map<uint64_t, std::string> bodies;
  while (!q.empty()) {
    const uint64_t e = q.front();
    q.pop_front();
    order.push_back(e);
    LiftedFunctionReport rep;
    rep.entry = e;
    rep.root = root_set.count(e) != 0;
    rep.name = names.count(e) ? names[e] : img.name_at(e);
    if (rep.name.empty()) rep.name = "sub_" + hex_plain(e);
    const Function* f = prog.function_at(e);
    if (!f) {
      rep.diagnostic = "callee " + hex_addr(e) + " was not recovered by CFG analysis";
      reps[e] = rep;
      continue;
    }
    rep.blocks = f->blocks.size();
    rep.insns = f->insn_count;
    rep.jump_tables = f->jump_tables.size();
    FunctionLifter fl(img, dec, *f, opt.comments, relocs);
    std::string body, err;
    rep.lifted = fl.run(body, err);
    // Callees are needed even for rejected functions' reports; collect from the CFG.
    for (const auto& c : f->calls)
      if (c.direct) rep.callees.push_back(c.target);
    for (const auto& [a, t] : f->tail_calls) rep.callees.push_back(t);
    std::sort(rep.callees.begin(), rep.callees.end());
    rep.callees.erase(std::unique(rep.callees.begin(), rep.callees.end()), rep.callees.end());
    if (rep.lifted) bodies[e] = std::move(body);
    else rep.diagnostic = err;
    for (uint64_t c : rep.callees)
      if (seen.insert(c).second) q.push_back(c);
    reps[e] = std::move(rep);
  }
  // A function that calls (or tail-calls) a rejected function cannot be lifted either.
  for (bool changed = true; changed;) {
    changed = false;
    for (auto& [e, rep] : reps) {
      if (!rep.lifted) continue;
      for (uint64_t c : rep.callees) {
        const auto& cr = reps.at(c);
        if (!cr.lifted) {
          rep.lifted = false;
          rep.diagnostic = "calls rejected function " + cr.name + " (" + hex_addr(c) + "): " + cr.diagnostic;
          changed = true;
          break;
        }
      }
    }
  }

  LiftResult res;
  std::string& o = res.source;
  o += "// Generated by vi_recomp lift";
  if (!opt.source_label.empty()) o += " from " + comment_text(opt.source_label);
  o += ". DO NOT EDIT.\n// Guest preferred image base: " + hex_addr(img.image_base) + "\n";
  o += "#include <bit>\n#include \"vi/recomp/lifted_rt.h\"\n\n";
  o += "#pragma warning(disable : 4102 4189 4100 4702 4146 4065)  // labels/locals/unreachable in generated code\n\n";
  o += "namespace {\nusing namespace vi::lrt;\nuint64_t g_delta = 0;  // runtime base - preferred base\n";
  o += "inline uint64_t G(uint64_t va) { return va + g_delta; }\n\n";
  for (uint64_t e : order)
    if (reps[e].lifted) o += "static void " + fname(e) + "(GuestCpu& c);  // " + comment_text(reps[e].name) + "\n";
  o += "\n";
  for (uint64_t e : order)
    if (reps[e].lifted) o += "// ---- " + comment_text(reps[e].name) + " @ " + hex_addr(e) + "\n" + bodies[e] + "\n";
  o += "}  // namespace\n\n";
  o += "extern \"C\" const vi::lrt::LiftedFunction vi_lifted_functions[] = {\n";
  for (uint64_t e : order) {
    const auto& r = reps[e];
    o += "    {" + c_string(r.name) + ", " + hexu(e) + ", " + (r.lifted ? "&" + fname(e) : std::string("nullptr")) + ", " +
         (r.lifted ? std::string("nullptr") : c_string(r.diagnostic)) + "},\n";
  }
  o += "};\n";
  o += "extern \"C\" const size_t vi_lifted_function_count = " + std::to_string(order.size()) + ";\n";
  o += "extern \"C\" const uint64_t vi_lifted_preferred_base = " + hexu(img.image_base) + ";\n";
  o += "extern \"C\" void vi_lifted_set_runtime_base(uint64_t runtime_base) { g_delta = runtime_base - vi_lifted_preferred_base; }\n";

  for (uint64_t e : order) res.functions.push_back(reps[e]);
  return res;
}

json::Value lift_report_to_json(const LiftResult& r) {
  json::Value j = json::Value::object();
  size_t ok = 0;
  json::Value arr = json::Value::array();
  for (const auto& f : r.functions) {
    if (f.lifted) ++ok;
    json::Value o = json::Value::object();
    o["name"] = f.name;
    o["entry"] = hex_addr(f.entry);
    o["root"] = f.root;
    o["lifted"] = f.lifted;
    if (!f.lifted) o["diagnostic"] = f.diagnostic;
    o["blocks"] = static_cast<uint64_t>(f.blocks);
    o["insns"] = static_cast<uint64_t>(f.insns);
    o["jump_tables"] = static_cast<uint64_t>(f.jump_tables);
    json::Value c = json::Value::array();
    for (auto a : f.callees) c.push(hex_addr(a));
    o["callees"] = std::move(c);
    arr.push(std::move(o));
  }
  j["functions_total"] = static_cast<uint64_t>(r.functions.size());
  j["functions_lifted"] = static_cast<uint64_t>(ok);
  j["functions"] = std::move(arr);
  return j;
}

}  // namespace vi::recomp
