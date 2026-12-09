// Differential test of the lifter runtime (vi/recomp/lifted_rt.h) against the real CPU: every ALU
// helper is compared with native execution of the same instruction (stubs assembled with the Zydis
// encoder into a W^X ExecBuffer) over random + edge-case operands, for 8/16/32/64-bit widths.
// Only flags the SDM defines for each instruction are compared.
#include <Zydis/Zydis.h>

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include "vi/core/test.h"
#include "vi/recomp/exec_buffer.h"
#include "vi/recomp/lifted_rt.h"

using namespace vi::recomp;
using namespace vi::lrt;

namespace {

constexpr uint64_t kCF = 1, kPF = 4, kZF = 0x40, kSF = 0x80, kOF = 0x800;
constexpr uint64_t kAll = kCF | kPF | kZF | kSF | kOF;

struct Op {
  enum Kind { Reg, Mem, Imm } kind;
  ZydisRegister reg = ZYDIS_REGISTER_NONE;
  int64_t disp = 0;
  uint64_t imm = 0;
};
Op R(ZydisRegister r) { return {Op::Reg, r, 0, 0}; }
Op M(ZydisRegister base, int64_t disp) { return {Op::Mem, base, disp, 0}; }

class Asm {
 public:
  void emit(ZydisMnemonic m, std::initializer_list<Op> ops) {
    ZydisEncoderRequest req;
    std::memset(&req, 0, sizeof req);
    req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
    req.mnemonic = m;
    req.operand_count = static_cast<ZyanU8>(ops.size());
    int i = 0;
    for (const Op& o : ops) {
      ZydisEncoderOperand& e = req.operands[i++];
      if (o.kind == Op::Reg) {
        e.type = ZYDIS_OPERAND_TYPE_REGISTER;
        e.reg.value = o.reg;
      } else if (o.kind == Op::Mem) {
        e.type = ZYDIS_OPERAND_TYPE_MEMORY;
        e.mem.base = o.reg;
        e.mem.displacement = o.disp;
        e.mem.size = 8;
      } else {
        e.type = ZYDIS_OPERAND_TYPE_IMMEDIATE;
        e.imm.u = o.imm;
      }
    }
    uint8_t buf[ZYDIS_MAX_INSTRUCTION_LENGTH];
    ZyanUSize len = sizeof buf;
    if (!ZYAN_SUCCESS(ZydisEncoderEncodeInstruction(&req, buf, &len))) {
      ok = false;
      return;
    }
    code.insert(code.end(), buf, buf + len);
  }
  std::vector<uint8_t> code;
  bool ok = true;
};

ZydisRegister sized(ZydisRegister r64, unsigned w) {
  const ZydisRegister rax[] = {ZYDIS_REGISTER_AL, ZYDIS_REGISTER_AX, ZYDIS_REGISTER_EAX, ZYDIS_REGISTER_RAX};
  const ZydisRegister rdx[] = {ZYDIS_REGISTER_DL, ZYDIS_REGISTER_DX, ZYDIS_REGISTER_EDX, ZYDIS_REGISTER_RDX};
  const ZydisRegister r10[] = {ZYDIS_REGISTER_R10B, ZYDIS_REGISTER_R10W, ZYDIS_REGISTER_R10D, ZYDIS_REGISTER_R10};
  const int k = w == 8 ? 0 : w == 16 ? 1 : w == 32 ? 2 : 3;
  if (r64 == ZYDIS_REGISTER_RAX) return rax[k];
  if (r64 == ZYDIS_REGISTER_RDX) return rdx[k];
  return r10[k];
}

enum class Shape { Binary, Unary, Shift, MulDiv };

// out[0] = rax, out[1] = rflags (binary/unary/shift) or rdx (muldiv), out[2] = rflags (muldiv)
using StubFn = void (*)(uint64_t a, uint64_t b, uint64_t* out, uint64_t extra);

std::vector<uint8_t> make_stub(ZydisMnemonic m, unsigned w, Shape shape) {
  Asm a;
  if (shape != Shape::MulDiv) {
    a.emit(ZYDIS_MNEMONIC_PUSH, {R(ZYDIS_REGISTER_R9)});  // incoming flags image
    a.emit(ZYDIS_MNEMONIC_POPFQ, {});
    a.emit(ZYDIS_MNEMONIC_MOV, {R(ZYDIS_REGISTER_RAX), R(ZYDIS_REGISTER_RCX)});
    if (shape == Shape::Binary) {
      a.emit(m, {R(sized(ZYDIS_REGISTER_RAX, w)), R(sized(ZYDIS_REGISTER_RDX, w))});
    } else if (shape == Shape::Unary) {
      a.emit(m, {R(sized(ZYDIS_REGISTER_RAX, w))});
    } else {
      a.emit(ZYDIS_MNEMONIC_MOV, {R(ZYDIS_REGISTER_RCX), R(ZYDIS_REGISTER_RDX)});
      a.emit(m, {R(sized(ZYDIS_REGISTER_RAX, w)), R(ZYDIS_REGISTER_CL)});
    }
    a.emit(ZYDIS_MNEMONIC_PUSHFQ, {});
    a.emit(ZYDIS_MNEMONIC_POP, {R(ZYDIS_REGISTER_RDX)});
    a.emit(ZYDIS_MNEMONIC_MOV, {M(ZYDIS_REGISTER_R8, 0), R(ZYDIS_REGISTER_RAX)});
    a.emit(ZYDIS_MNEMONIC_MOV, {M(ZYDIS_REGISTER_R8, 8), R(ZYDIS_REGISTER_RDX)});
  } else {
    a.emit(ZYDIS_MNEMONIC_MOV, {R(ZYDIS_REGISTER_RAX), R(ZYDIS_REGISTER_RCX)});
    a.emit(ZYDIS_MNEMONIC_MOV, {R(ZYDIS_REGISTER_R10), R(ZYDIS_REGISTER_RDX)});
    a.emit(ZYDIS_MNEMONIC_MOV, {R(ZYDIS_REGISTER_RDX), R(ZYDIS_REGISTER_R9)});
    a.emit(m, {R(sized(ZYDIS_REGISTER_R10, w))});
    a.emit(ZYDIS_MNEMONIC_PUSHFQ, {});
    a.emit(ZYDIS_MNEMONIC_POP, {R(ZYDIS_REGISTER_R11)});
    a.emit(ZYDIS_MNEMONIC_MOV, {M(ZYDIS_REGISTER_R8, 0), R(ZYDIS_REGISTER_RAX)});
    a.emit(ZYDIS_MNEMONIC_MOV, {M(ZYDIS_REGISTER_R8, 8), R(ZYDIS_REGISTER_RDX)});
    a.emit(ZYDIS_MNEMONIC_MOV, {M(ZYDIS_REGISTER_R8, 16), R(ZYDIS_REGISTER_R11)});
  }
  a.emit(ZYDIS_MNEMONIC_RET, {});
  if (!a.ok) return {};
  return a.code;
}

uint64_t splitmix(uint64_t& s) {
  uint64_t z = (s += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

// Random operand with a bias towards edge values (0, 1, all-ones, sign bit, sign-1) of width w.
uint64_t operand(uint64_t& s, unsigned w) {
  const uint64_t mask = w == 64 ? ~0ull : ((1ull << w) - 1), sign = 1ull << (w - 1);
  const uint64_t r = splitmix(s);
  switch (r % 10) {
    case 0: return 0;
    case 1: return 1;
    case 2: return mask;
    case 3: return sign;
    case 4: return sign - 1;
    case 5: return splitmix(s) & 0xFF;
    default: return splitmix(s);  // upper garbage beyond w on purpose: must be ignored
  }
}

uint64_t flags_image(const Flags& f) {
  return 0x202 | (f.cf ? kCF : 0) | (f.pf ? kPF : 0) | (f.zf ? kZF : 0) | (f.sf ? kSF : 0) | (f.of ? kOF : 0);
}
uint64_t flags_bits(const Flags& f) { return flags_image(f) & kAll; }

template <unsigned W>
uint64_t lifted(ZydisMnemonic m, Flags& f, uint64_t a, uint64_t b) {
  switch (m) {
    case ZYDIS_MNEMONIC_ADD: return add<W>(f, a, b);
    case ZYDIS_MNEMONIC_ADC: return adc<W>(f, a, b);
    case ZYDIS_MNEMONIC_SUB: return sub<W>(f, a, b);
    case ZYDIS_MNEMONIC_SBB: return sbb<W>(f, a, b);
    case ZYDIS_MNEMONIC_AND: return and_<W>(f, a, b);
    case ZYDIS_MNEMONIC_OR: return or_<W>(f, a, b);
    case ZYDIS_MNEMONIC_XOR: return xor_<W>(f, a, b);
    case ZYDIS_MNEMONIC_INC: return inc<W>(f, a);
    case ZYDIS_MNEMONIC_DEC: return dec<W>(f, a);
    case ZYDIS_MNEMONIC_NEG: return neg<W>(f, a);
    case ZYDIS_MNEMONIC_SHL: return shl<W>(f, a, b);
    case ZYDIS_MNEMONIC_SHR: return shr<W>(f, a, b);
    case ZYDIS_MNEMONIC_SAR: return sar<W>(f, a, b);
    case ZYDIS_MNEMONIC_ROL: return rol<W>(f, a, b);
    case ZYDIS_MNEMONIC_ROR: return ror<W>(f, a, b);
    case ZYDIS_MNEMONIC_IMUL: return imul_trunc<W>(f, a, b);
    case ZYDIS_MNEMONIC_BT: bt<W>(f, a, b); return a;
    case ZYDIS_MNEMONIC_BTS: return bts<W>(f, a, b);
    case ZYDIS_MNEMONIC_BTR: return btr<W>(f, a, b);
    case ZYDIS_MNEMONIC_BTC: return btc<W>(f, a, b);
    default: return 0;
  }
}

// Flags the SDM defines for this instruction / count.
uint64_t defined_flags(ZydisMnemonic m, unsigned w, uint64_t b) {
  const unsigned c = static_cast<unsigned>(b & (w == 64 ? 63 : 31));
  switch (m) {
    case ZYDIS_MNEMONIC_IMUL: return kCF | kOF;
    case ZYDIS_MNEMONIC_BT:
    case ZYDIS_MNEMONIC_BTS:
    case ZYDIS_MNEMONIC_BTR:
    case ZYDIS_MNEMONIC_BTC: return kCF | kZF;  // ZF unaffected per SDM; OF/SF/PF undefined
    case ZYDIS_MNEMONIC_SHL:
    case ZYDIS_MNEMONIC_SHR: {
      if (c == 0) return kAll;  // unchanged
      uint64_t d = kPF | kZF | kSF;
      if (c < w) d |= kCF;  // CF undefined for count >= operand size
      if (c == 1) d |= kOF;
      return d;
    }
    case ZYDIS_MNEMONIC_SAR: {
      if (c == 0) return kAll;
      uint64_t d = kPF | kZF | kSF | kCF;
      if (c == 1) d |= kOF;
      return d;
    }
    case ZYDIS_MNEMONIC_ROL:
    case ZYDIS_MNEMONIC_ROR: {
      if (c == 0) return kAll;
      uint64_t d = kCF | kPF | kZF | kSF;  // PF/ZF/SF unaffected -> must equal the input
      if (c == 1) d |= kOF;
      return d;
    }
    default: return kAll;
  }
}

struct Stats {
  uint64_t runs = 0, bad = 0;
};

template <unsigned W>
void check_alu(ExecBuffer& buf, size_t off, ZydisMnemonic m, Shape shape, Stats& st) {
  uint64_t seed = 0x1234 + static_cast<uint64_t>(m) * 131 + W;
  const uint64_t mask = W == 64 ? ~0ull : ((1ull << (W & 63)) - 1);
  for (int it = 0; it < 20000; ++it) {
    const uint64_t a = operand(seed, W);
    uint64_t b = operand(seed, W);
    if (shape == Shape::Shift) b = splitmix(seed) % (it % 4 == 0 ? 256 : 70);
    Flags fin;
    const uint64_t r = splitmix(seed);
    fin.cf = r & 1;
    fin.pf = (r >> 1) & 1;
    fin.zf = (r >> 2) & 1;
    fin.sf = (r >> 3) & 1;
    fin.of = (r >> 4) & 1;
    uint64_t out[2] = {};
    buf.fn<StubFn>(off)(a, b, out, flags_image(fin));
    Flags f = fin;
    const uint64_t res = lifted<W>(m, f, a, b);
    const uint64_t dm = defined_flags(m, W, b);
    const bool ok = (out[0] & mask) == (res & mask) && ((out[1] & dm) == (flags_bits(f) & dm));
    ++st.runs;
    if (!ok && ++st.bad <= 8)
      std::printf("    MISMATCH %s/%u a=%llx b=%llx fl_in=%llx native=%llx fl=%llx lifted=%llx fl=%llx (mask %llx)\n",
                  ZydisMnemonicGetString(m), W, (unsigned long long)a, (unsigned long long)b,
                  (unsigned long long)flags_image(fin), (unsigned long long)(out[0] & mask),
                  (unsigned long long)(out[1] & kAll), (unsigned long long)(res & mask),
                  (unsigned long long)flags_bits(f), (unsigned long long)dm);
  }
}

template <unsigned W>
void check_muldiv(ExecBuffer& buf, size_t off, ZydisMnemonic m, Stats& st) {
  uint64_t seed = 0x777 + static_cast<uint64_t>(m) * 17 + W;
  const uint64_t mask = W == 64 ? ~0ull : ((1ull << (W & 63)) - 1);
  const uint64_t sign = 1ull << (W - 1);
  for (int it = 0; it < 20000; ++it) {
    uint64_t a = splitmix(seed), src = operand(seed, W), d0 = splitmix(seed);
    if (m == ZYDIS_MNEMONIC_DIV) {
      if ((src & mask) == 0) src |= 1;
      const uint64_t dv = src & mask;
      // Dividend high part < divisor guarantees the quotient fits (no #DE).
      if constexpr (W == 8) a = (a & ~0xFF00ull) | ((((a >> 8) & 0xFF) % dv) << 8);
      else d0 = (d0 & ~mask) | ((d0 & mask) % dv);
    } else if (m == ZYDIS_MNEMONIC_IDIV) {
      if ((src & mask) == 0) src |= 1;
      const int64_t dv = sext<W>(src);
      if constexpr (W == 64) {
        // 128-bit dividend = q*d + r with |r| < |d|, sign(r) = sign(dividend): wide but never #DE.
        const int64_t q = static_cast<int64_t>(splitmix(seed)) >> (2 + splitmix(seed) % 30);
        const int64_t d = static_cast<int64_t>(splitmix(seed)) >> 33;
        src = static_cast<uint64_t>(d == 0 ? 7 : d);
        const int64_t dd = static_cast<int64_t>(src);
        __int64 hi;
        const uint64_t lo = static_cast<uint64_t>(_mul128(q, dd, &hi));
        const bool neg = hi < 0 || (hi == 0 && lo == 0 && (splitmix(seed) & 1));
        const uint64_t ad = dd < 0 ? 0 - static_cast<uint64_t>(dd) : static_cast<uint64_t>(dd);
        const uint64_t mag = splitmix(seed) % ad;
        const int64_t rr = neg ? -static_cast<int64_t>(mag) : static_cast<int64_t>(mag);
        const uint64_t nlo = lo + static_cast<uint64_t>(rr);
        const int64_t carry = (rr >= 0) ? (nlo < lo ? 1 : 0) : (nlo > lo ? -1 : 0);
        a = nlo;
        d0 = static_cast<uint64_t>(hi + carry);
      } else {
        // Sign-extended dividend (cbw/cwd/cdq style) of the low half; exclude MIN / -1.
        if (sext<W>(a) == -static_cast<int64_t>(sign) && dv == -1) a ^= 1;
        const bool neg = (a & sign) != 0;
        if constexpr (W == 8) a = (a & ~0xFF00ull) | (neg ? 0xFF00ull : 0);
        else d0 = (d0 & ~mask) | (neg ? mask : 0);
      }
    }
    uint64_t out[3] = {};
    buf.fn<StubFn>(off)(a, src, out, d0);
    GuestCpu c;
    c.gpr[RAX] = a;
    c.gpr[RDX] = d0;
    Flags f;
    if (m == ZYDIS_MNEMONIC_MUL) mul1<W>(f, c, src);
    else if (m == ZYDIS_MNEMONIC_IMUL) imul1<W>(f, c, src);
    else if (m == ZYDIS_MNEMONIC_DIV) div1<W>(c, src, 0);
    else idiv1<W>(c, src, 0);
    bool ok = out[0] == c.gpr[RAX] && out[1] == c.gpr[RDX];
    if (m == ZYDIS_MNEMONIC_MUL || m == ZYDIS_MNEMONIC_IMUL)
      ok = ok && ((out[2] & (kCF | kOF)) == (flags_bits(f) & (kCF | kOF)));
    ++st.runs;
    if (!ok && ++st.bad <= 8)
      std::printf("    MISMATCH %s/%u rax=%llx rdx=%llx src=%llx native=%llx:%llx lifted=%llx:%llx\n",
                  ZydisMnemonicGetString(m), W, (unsigned long long)a, (unsigned long long)d0, (unsigned long long)src,
                  (unsigned long long)out[1], (unsigned long long)out[0], (unsigned long long)c.gpr[RDX],
                  (unsigned long long)c.gpr[RAX]);
  }
}

}  // namespace

VI_TEST(lifter_rt_alu_flags_match_native) {
  struct Spec {
    ZydisMnemonic m;
    Shape shape;
    bool has8;
  };
  const Spec specs[] = {
      {ZYDIS_MNEMONIC_ADD, Shape::Binary, true}, {ZYDIS_MNEMONIC_ADC, Shape::Binary, true},
      {ZYDIS_MNEMONIC_SUB, Shape::Binary, true}, {ZYDIS_MNEMONIC_SBB, Shape::Binary, true},
      {ZYDIS_MNEMONIC_AND, Shape::Binary, true}, {ZYDIS_MNEMONIC_OR, Shape::Binary, true},
      {ZYDIS_MNEMONIC_XOR, Shape::Binary, true}, {ZYDIS_MNEMONIC_IMUL, Shape::Binary, false},
      {ZYDIS_MNEMONIC_INC, Shape::Unary, true},  {ZYDIS_MNEMONIC_DEC, Shape::Unary, true},
      {ZYDIS_MNEMONIC_NEG, Shape::Unary, true},  {ZYDIS_MNEMONIC_SHL, Shape::Shift, true},
      {ZYDIS_MNEMONIC_SHR, Shape::Shift, true},  {ZYDIS_MNEMONIC_SAR, Shape::Shift, true},
      {ZYDIS_MNEMONIC_ROL, Shape::Shift, true},  {ZYDIS_MNEMONIC_ROR, Shape::Shift, true},
      {ZYDIS_MNEMONIC_BT, Shape::Binary, false}, {ZYDIS_MNEMONIC_BTS, Shape::Binary, false},
      {ZYDIS_MNEMONIC_BTR, Shape::Binary, false}, {ZYDIS_MNEMONIC_BTC, Shape::Binary, false},
  };
  ExecBuffer buf(1 << 16);
  VI_REQUIRE(buf.valid());
  struct Item {
    ZydisMnemonic m;
    Shape shape;
    unsigned w;
    size_t off;
  };
  std::vector<Item> items;
  for (const auto& s : specs)
    for (unsigned w : {8u, 16u, 32u, 64u}) {
      if (w == 8 && !s.has8) continue;
      auto code = make_stub(s.m, w, s.shape);
      VI_REQUIRE(!code.empty());
      const size_t off = buf.append(code);
      VI_REQUIRE(off != SIZE_MAX);
      items.push_back({s.m, s.shape, w, off});
    }
  VI_REQUIRE(buf.seal());
  Stats st;
  for (const auto& it : items) {
    switch (it.w) {
      case 8: check_alu<8>(buf, it.off, it.m, it.shape, st); break;
      case 16: check_alu<16>(buf, it.off, it.m, it.shape, st); break;
      case 32: check_alu<32>(buf, it.off, it.m, it.shape, st); break;
      default: check_alu<64>(buf, it.off, it.m, it.shape, st); break;
    }
  }
  std::printf("    %zu (instruction, width) stubs, %llu native-vs-lifted comparisons, %llu mismatches\n", items.size(),
              (unsigned long long)st.runs, (unsigned long long)st.bad);
  VI_CHECK_EQ(st.bad, uint64_t{0});
}

VI_TEST(lifter_rt_mul_div_match_native) {
  ExecBuffer buf(1 << 16);
  VI_REQUIRE(buf.valid());
  struct Item {
    ZydisMnemonic m;
    unsigned w;
    size_t off;
  };
  std::vector<Item> items;
  for (ZydisMnemonic m : {ZYDIS_MNEMONIC_MUL, ZYDIS_MNEMONIC_IMUL, ZYDIS_MNEMONIC_DIV, ZYDIS_MNEMONIC_IDIV})
    for (unsigned w : {8u, 16u, 32u, 64u}) {
      auto code = make_stub(m, w, Shape::MulDiv);
      VI_REQUIRE(!code.empty());
      const size_t off = buf.append(code);
      VI_REQUIRE(off != SIZE_MAX);
      items.push_back({m, w, off});
    }
  VI_REQUIRE(buf.seal());
  Stats st;
  for (const auto& it : items) {
    switch (it.w) {
      case 8: check_muldiv<8>(buf, it.off, it.m, st); break;
      case 16: check_muldiv<16>(buf, it.off, it.m, st); break;
      case 32: check_muldiv<32>(buf, it.off, it.m, st); break;
      default: check_muldiv<64>(buf, it.off, it.m, st); break;
    }
  }
  std::printf("    %zu stubs, %llu native-vs-lifted comparisons, %llu mismatches\n", items.size(),
              (unsigned long long)st.runs, (unsigned long long)st.bad);
  VI_CHECK_EQ(st.bad, uint64_t{0});
}

VI_TEST(lifter_rt_divide_errors_fault) {
  GuestCpu c;
  c.gpr[RAX] = 10;
  c.gpr[RDX] = 0;
  bool threw = false;
  try {
    div1<32>(c, 0, 0x1234);
  } catch (const GuestFault& e) {
    threw = e.guest_addr == 0x1234;
  }
  VI_CHECK(threw);
  c.gpr[RDX] = 5;  // quotient overflow: 5:10 / 2 >= 2^32
  threw = false;
  try {
    div1<32>(c, 2, 1);
  } catch (const GuestFault&) {
    threw = true;
  }
  VI_CHECK(threw);
  c.gpr[RAX] = 0x8000000000000000ull;  // INT64_MIN / -1
  c.gpr[RDX] = ~0ull;
  threw = false;
  try {
    idiv1<64>(c, ~0ull, 2);
  } catch (const GuestFault&) {
    threw = true;
  }
  VI_CHECK(threw);
}
