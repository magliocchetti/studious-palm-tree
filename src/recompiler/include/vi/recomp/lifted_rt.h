#pragma once
// Header-only runtime for C++ emitted by the vi_recomp lifter (lifter_c.h).
//
// Model: guest and host share one address space (guest memory accesses are plain host loads/stores);
// guest GPRs live in GuestCpu; arithmetic flags (CF PF ZF SF OF) are function-local (compiled x86-64
// code never keeps flags live across call/ret). Integer semantics follow the Intel SDM / AMD APM.
// Flags documented as UNDEFINED by the SDM (e.g. SF/ZF/PF after IMUL/MUL, OF after multi-bit shifts,
// everything after DIV) receive deterministic values here that need not match hardware; compiled code
// never reads them.
#include <intrin.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

namespace vi::lrt {

enum : int { RAX = 0, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };

struct GuestCpu {
  uint64_t gpr[16] = {};  // x86 encoding order: rax rcx rdx rbx rsp rbp rsi rdi r8..r15
};

struct Flags {
  bool cf = false, pf = false, zf = false, sf = false, of = false;
};

struct GuestFault : std::runtime_error {
  uint64_t guest_addr;
  GuestFault(const std::string& what, uint64_t addr) : std::runtime_error(what), guest_addr(addr) {}
};
[[noreturn]] inline void fault(const char* what, uint64_t guest_addr) {
  char buf[64];
  std::snprintf(buf, sizeof buf, " at guest 0x%llx", static_cast<unsigned long long>(guest_addr));
  throw GuestFault(std::string(what) + buf, guest_addr);
}

using LiftedFn = void (*)(GuestCpu&);
struct LiftedFunction {
  const char* name;
  uint64_t guest_va;       // address at the image's preferred base
  LiftedFn fn;             // nullptr if the function was rejected
  const char* diagnostic;  // why it was rejected (nullptr if lifted)
};

template <unsigned W>
inline constexpr uint64_t kMask = W >= 64 ? ~0ull : ((1ull << (W & 63)) - 1);
template <unsigned W>
inline constexpr uint64_t kSign = 1ull << (W - 1);

template <unsigned W>
inline int64_t sext(uint64_t v) {
  if constexpr (W >= 64) {
    return static_cast<int64_t>(v);
  } else {
    v &= kMask<W>;
    return static_cast<int64_t>((v ^ kSign<W>) - kSign<W>);
  }
}
inline bool parity(uint64_t v) { return (std::popcount(static_cast<unsigned>(v & 0xFF)) & 1) == 0; }
template <unsigned W>
inline void szp(Flags& f, uint64_t r) {
  f.zf = (r & kMask<W>) == 0;
  f.sf = (r & kSign<W>) != 0;
  f.pf = parity(r);
}

// ---- register writes (8-bit / 16-bit merge, 32-bit zero-extends, 64-bit replaces) ----
inline void w8l(uint64_t& r, uint64_t v) { r = (r & ~0xFFull) | (v & 0xFF); }
inline void w8h(uint64_t& r, uint64_t v) { r = (r & ~0xFF00ull) | ((v & 0xFF) << 8); }
inline void w16(uint64_t& r, uint64_t v) { r = (r & ~0xFFFFull) | (v & 0xFFFF); }
inline void w32(uint64_t& r, uint64_t v) { r = v & 0xFFFFFFFFull; }

// ---- memory ----
template <unsigned W>
inline uint64_t ld(uint64_t a) {
  if constexpr (W == 8) {
    uint8_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), 1);
    return v;
  } else if constexpr (W == 16) {
    uint16_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), 2);
    return v;
  } else if constexpr (W == 32) {
    uint32_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), 4);
    return v;
  } else {
    uint64_t v;
    std::memcpy(&v, reinterpret_cast<const void*>(a), 8);
    return v;
  }
}
template <unsigned W>
inline void st(uint64_t a, uint64_t v) {
  std::memcpy(reinterpret_cast<void*>(a), &v, W / 8);  // little-endian: low bytes first
}

// ---- ALU with flags ----
template <unsigned W>
inline uint64_t add(Flags& f, uint64_t a, uint64_t b) {
  a &= kMask<W>;
  b &= kMask<W>;
  const uint64_t r = (a + b) & kMask<W>;
  f.cf = r < a;
  f.of = ((a ^ r) & (b ^ r) & kSign<W>) != 0;
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t adc(Flags& f, uint64_t a, uint64_t b) {
  a &= kMask<W>;
  b &= kMask<W>;
  const uint64_t c = f.cf ? 1 : 0;
  const uint64_t r = (a + b + c) & kMask<W>;
  f.cf = c ? (r <= a) : (r < a);
  f.of = ((a ^ r) & (b ^ r) & kSign<W>) != 0;
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t sub(Flags& f, uint64_t a, uint64_t b) {
  a &= kMask<W>;
  b &= kMask<W>;
  const uint64_t r = (a - b) & kMask<W>;
  f.cf = a < b;
  f.of = ((a ^ b) & (a ^ r) & kSign<W>) != 0;
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t sbb(Flags& f, uint64_t a, uint64_t b) {
  a &= kMask<W>;
  b &= kMask<W>;
  const uint64_t c = f.cf ? 1 : 0;
  const uint64_t r = (a - b - c) & kMask<W>;
  f.cf = c ? (a <= b) : (a < b);
  f.of = ((a ^ b) & (a ^ r) & kSign<W>) != 0;
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t logic(Flags& f, uint64_t r) {
  r &= kMask<W>;
  f.cf = f.of = false;
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t and_(Flags& f, uint64_t a, uint64_t b) { return logic<W>(f, a & b); }
template <unsigned W>
inline uint64_t or_(Flags& f, uint64_t a, uint64_t b) { return logic<W>(f, a | b); }
template <unsigned W>
inline uint64_t xor_(Flags& f, uint64_t a, uint64_t b) { return logic<W>(f, a ^ b); }
template <unsigned W>
inline uint64_t inc(Flags& f, uint64_t a) {  // CF preserved
  a &= kMask<W>;
  const uint64_t r = (a + 1) & kMask<W>;
  f.of = r == kSign<W>;
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t dec(Flags& f, uint64_t a) {  // CF preserved
  a &= kMask<W>;
  const uint64_t r = (a - 1) & kMask<W>;
  f.of = a == kSign<W>;
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t neg(Flags& f, uint64_t a) {
  a &= kMask<W>;
  const uint64_t r = (0 - a) & kMask<W>;
  f.cf = a != 0;
  f.of = a == kSign<W>;
  szp<W>(f, r);
  return r;
}

// Shift/rotate counts are masked to 5 bits (6 for 64-bit operands); a masked count of 0 leaves flags alone.
template <unsigned W>
inline unsigned shift_count(uint64_t c) {
  return static_cast<unsigned>(c & (W == 64 ? 63u : 31u));
}
template <unsigned W>
inline uint64_t shl(Flags& f, uint64_t a, uint64_t count) {
  const unsigned c = shift_count<W>(count);
  a &= kMask<W>;
  if (c == 0) return a;
  const uint64_t r = (a << c) & kMask<W>;
  f.cf = c <= W ? ((a >> (W - c)) & 1) != 0 : false;  // undefined for c >= W (8/16-bit only)
  f.of = (((r & kSign<W>) != 0) != f.cf);              // defined for c == 1
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t shr(Flags& f, uint64_t a, uint64_t count) {
  const unsigned c = shift_count<W>(count);
  a &= kMask<W>;
  if (c == 0) return a;
  const uint64_t r = a >> c;
  f.cf = ((a >> (c - 1)) & 1) != 0;
  f.of = (a & kSign<W>) != 0;  // defined for c == 1: MSB of the original operand
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t sar(Flags& f, uint64_t a, uint64_t count) {
  const unsigned c = shift_count<W>(count);
  if (c == 0) return a & kMask<W>;
  const int64_t sa = sext<W>(a);
  const uint64_t r = static_cast<uint64_t>(sa >> (c > 63 ? 63 : c)) & kMask<W>;
  f.cf = ((sa >> (c - 1 > 63 ? 63 : c - 1)) & 1) != 0;
  f.of = false;  // defined (0) for c == 1
  szp<W>(f, r);
  return r;
}
template <unsigned W>
inline uint64_t rol(Flags& f, uint64_t a, uint64_t count) {  // only CF/OF affected
  const unsigned c = shift_count<W>(count);
  a &= kMask<W>;
  if (c == 0) return a;
  const unsigned rc = c % W;
  const uint64_t r = rc ? (((a << rc) | (a >> (W - rc))) & kMask<W>) : a;
  f.cf = (r & 1) != 0;
  f.of = (((r & kSign<W>) != 0) != f.cf);  // defined for c == 1
  return r;
}
template <unsigned W>
inline uint64_t ror(Flags& f, uint64_t a, uint64_t count) {  // only CF/OF affected
  const unsigned c = shift_count<W>(count);
  a &= kMask<W>;
  if (c == 0) return a;
  const unsigned rc = c % W;
  const uint64_t r = rc ? (((a >> rc) | (a << (W - rc))) & kMask<W>) : a;
  f.cf = (r & kSign<W>) != 0;
  f.of = (((r >> (W - 1)) ^ (r >> (W - 2))) & 1) != 0;  // defined for c == 1
  return r;
}

// Two/three-operand IMUL: truncated signed product; CF = OF = (product does not fit in W bits).
template <unsigned W>
inline uint64_t imul_trunc(Flags& f, uint64_t a, uint64_t b) {
  uint64_t r;
  bool ovf;
  if constexpr (W == 64) {
    __int64 hi;
    const __int64 lo = _mul128(static_cast<__int64>(a), static_cast<__int64>(b), &hi);
    r = static_cast<uint64_t>(lo);
    ovf = hi != (lo >> 63);
  } else {
    const int64_t p = sext<W>(a) * sext<W>(b);  // |p| < 2^62 for W <= 32
    r = static_cast<uint64_t>(p) & kMask<W>;
    ovf = sext<W>(r) != p;
  }
  f.cf = f.of = ovf;
  szp<W>(f, r);  // SF/ZF/PF undefined per SDM
  return r;
}

// One-operand MUL / IMUL: AX / DX:AX / EDX:EAX / RDX:RAX = accumulator * src.
template <unsigned W>
inline void mul1(Flags& f, GuestCpu& c, uint64_t src) {
  uint64_t* R = c.gpr;
  bool hi_nz;
  if constexpr (W == 8) {
    const uint64_t p = (R[RAX] & 0xFF) * (src & 0xFF);
    w16(R[RAX], p);
    hi_nz = (p >> 8) != 0;
  } else if constexpr (W == 16) {
    const uint64_t p = (R[RAX] & 0xFFFF) * (src & 0xFFFF);
    w16(R[RAX], p);
    w16(R[RDX], p >> 16);
    hi_nz = (p >> 16) != 0;
  } else if constexpr (W == 32) {
    const uint64_t p = (R[RAX] & 0xFFFFFFFF) * (src & 0xFFFFFFFF);
    w32(R[RAX], p);
    w32(R[RDX], p >> 32);
    hi_nz = (p >> 32) != 0;
  } else {
    unsigned __int64 hi;
    const unsigned __int64 lo = _umul128(R[RAX], src, &hi);
    R[RAX] = lo;
    R[RDX] = hi;
    hi_nz = hi != 0;
  }
  f.cf = f.of = hi_nz;
}
template <unsigned W>
inline void imul1(Flags& f, GuestCpu& c, uint64_t src) {
  uint64_t* R = c.gpr;
  bool ovf;
  if constexpr (W == 64) {
    __int64 hi;
    const __int64 lo = _mul128(static_cast<__int64>(R[RAX]), static_cast<__int64>(src), &hi);
    R[RAX] = static_cast<uint64_t>(lo);
    R[RDX] = static_cast<uint64_t>(hi);
    ovf = hi != (lo >> 63);
  } else {
    const int64_t p = sext<W>(R[RAX]) * sext<W>(src);
    const uint64_t up = static_cast<uint64_t>(p);
    if constexpr (W == 8) {
      w16(R[RAX], up);
    } else if constexpr (W == 16) {
      w16(R[RAX], up);
      w16(R[RDX], up >> 16);
    } else {
      w32(R[RAX], up);
      w32(R[RDX], up >> 32);
    }
    ovf = sext<W>(up) != p;
  }
  f.cf = f.of = ovf;
}

// One-operand DIV / IDIV. #DE (divide error) on zero divisor or quotient overflow -> GuestFault.
template <unsigned W>
inline void div1(GuestCpu& c, uint64_t src, uint64_t guest_addr) {
  uint64_t* R = c.gpr;
  const uint64_t d = src & kMask<W>;
  if (d == 0) fault("#DE divide by zero", guest_addr);
  if constexpr (W == 8) {
    const uint64_t n = R[RAX] & 0xFFFF;
    const uint64_t q = n / d, r = n % d;
    if (q > 0xFF) fault("#DE quotient overflow", guest_addr);
    w16(R[RAX], (r << 8) | q);
  } else if constexpr (W == 16) {
    const uint64_t n = ((R[RDX] & 0xFFFF) << 16) | (R[RAX] & 0xFFFF);
    const uint64_t q = n / d, r = n % d;
    if (q > 0xFFFF) fault("#DE quotient overflow", guest_addr);
    w16(R[RAX], q);
    w16(R[RDX], r);
  } else if constexpr (W == 32) {
    const uint64_t n = ((R[RDX] & 0xFFFFFFFF) << 32) | (R[RAX] & 0xFFFFFFFF);
    const uint64_t q = n / d, r = n % d;
    if (q > 0xFFFFFFFF) fault("#DE quotient overflow", guest_addr);
    w32(R[RAX], q);
    w32(R[RDX], r);
  } else {
    if (R[RDX] >= d) fault("#DE quotient overflow", guest_addr);
    unsigned __int64 r;
    const unsigned __int64 q = _udiv128(R[RDX], R[RAX], d, &r);
    R[RAX] = q;
    R[RDX] = r;
  }
}
template <unsigned W>
inline void idiv1(GuestCpu& c, uint64_t src, uint64_t guest_addr) {
  uint64_t* R = c.gpr;
  const int64_t d = sext<W>(src);
  if (d == 0) fault("#DE divide by zero", guest_addr);
  if constexpr (W < 64) {
    int64_t n;
    if constexpr (W == 8) n = sext<16>(R[RAX]);
    else if constexpr (W == 16) n = sext<32>(((R[RDX] & 0xFFFF) << 16) | (R[RAX] & 0xFFFF));
    else n = static_cast<int64_t>(((R[RDX] & 0xFFFFFFFF) << 32) | (R[RAX] & 0xFFFFFFFF));
    if (n == INT64_MIN && d == -1) fault("#DE quotient overflow", guest_addr);
    const int64_t q = n / d, r = n % d;  // C++ truncates toward zero, as IDIV does
    const int64_t lo = -static_cast<int64_t>(kSign<W>), hi = static_cast<int64_t>(kSign<W>) - 1;
    if (q < lo || q > hi) fault("#DE quotient overflow", guest_addr);
    if constexpr (W == 8) {
      w16(R[RAX], ((static_cast<uint64_t>(r) & 0xFF) << 8) | (static_cast<uint64_t>(q) & 0xFF));
    } else if constexpr (W == 16) {
      w16(R[RAX], static_cast<uint64_t>(q));
      w16(R[RDX], static_cast<uint64_t>(r));
    } else {
      w32(R[RAX], static_cast<uint64_t>(q));
      w32(R[RDX], static_cast<uint64_t>(r));
    }
  } else {
    // 128/64 signed division via magnitudes.
    const bool nneg = static_cast<int64_t>(R[RDX]) < 0;
    uint64_t hi = R[RDX], lo = R[RAX];
    if (nneg) {  // two's-complement negate the 128-bit dividend
      lo = ~lo + 1;
      hi = ~hi + (lo == 0 ? 1 : 0);
    }
    const uint64_t ad = d < 0 ? 0 - static_cast<uint64_t>(d) : static_cast<uint64_t>(d);
    if (hi >= ad) fault("#DE quotient overflow", guest_addr);
    unsigned __int64 ur;
    const unsigned __int64 uq = _udiv128(hi, lo, ad, &ur);
    const bool qneg = nneg != (d < 0);
    if (qneg ? uq > (1ull << 63) : uq > static_cast<uint64_t>(INT64_MAX)) fault("#DE quotient overflow", guest_addr);
    R[RAX] = qneg ? 0 - uq : uq;
    R[RDX] = nneg ? 0 - ur : ur;
  }
}

// BT/BTS/BTR/BTC with a register destination (bit offset taken modulo the operand size): CF = selected
// bit, ZF unaffected (SDM), OF/SF/PF undefined (left unchanged here).
template <unsigned W>
inline void bt(Flags& f, uint64_t base, uint64_t bit) {
  f.cf = ((base & kMask<W>) >> (bit & (W - 1))) & 1;
}
template <unsigned W>
inline uint64_t bts(Flags& f, uint64_t base, uint64_t bit) {
  bt<W>(f, base, bit);
  return (base | (1ull << (bit & (W - 1)))) & kMask<W>;
}
template <unsigned W>
inline uint64_t btr(Flags& f, uint64_t base, uint64_t bit) {
  bt<W>(f, base, bit);
  return (base & ~(1ull << (bit & (W - 1)))) & kMask<W>;
}
template <unsigned W>
inline uint64_t btc(Flags& f, uint64_t base, uint64_t bit) {
  bt<W>(f, base, bit);
  return (base ^ (1ull << (bit & (W - 1)))) & kMask<W>;
}

// Condition codes.
inline bool cc_o(const Flags& f) { return f.of; }
inline bool cc_b(const Flags& f) { return f.cf; }
inline bool cc_z(const Flags& f) { return f.zf; }
inline bool cc_be(const Flags& f) { return f.cf || f.zf; }
inline bool cc_s(const Flags& f) { return f.sf; }
inline bool cc_p(const Flags& f) { return f.pf; }
inline bool cc_l(const Flags& f) { return f.sf != f.of; }
inline bool cc_le(const Flags& f) { return f.zf || (f.sf != f.of); }

}  // namespace vi::lrt

// Symbols defined by every lifted translation unit.
extern "C" const vi::lrt::LiftedFunction vi_lifted_functions[];
extern "C" const size_t vi_lifted_function_count;
extern "C" const uint64_t vi_lifted_preferred_base;
extern "C" void vi_lifted_set_runtime_base(uint64_t runtime_base);
