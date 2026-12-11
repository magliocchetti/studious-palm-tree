#pragma once
// Bit-exact evaluation of the pure integer / bit-movement IR operations on one lane. Shared by constant propagation
// (passes.cpp) and the interpreter, so a folded constant and an interpreted value can never disagree.
#include <bit>
#include <cstdint>

#include "vi/gpu_xlat/ir.h"

namespace vi::gpu_xlat::ir {

constexpr unsigned type_bits(Type t) {
  switch (t) {
    case Type::I1: return 1;
    case Type::F16: return 16;
    case Type::I64: return 64;
    case Type::None: return 0;
    default: return 32;
  }
}

constexpr uint64_t type_mask(Type t) {
  const unsigned b = type_bits(t);
  return b >= 64 ? ~uint64_t{0} : (uint64_t{1} << b) - 1;
}

constexpr bool is_foldable(Op op) {
  switch (op) {
    case Op::Add: case Op::Sub: case Op::Mul: case Op::MulHiU: case Op::MulHiS:
    case Op::And: case Op::Or: case Op::Xor: case Op::Not:
    case Op::Shl: case Op::LShr: case Op::AShr:
    case Op::UMin: case Op::UMax: case Op::SMin: case Op::SMax:
    case Op::BfeU: case Op::BfeS: case Op::ICmp: case Op::Select:
    case Op::ZExt: case Op::SExt: case Op::Trunc: case Op::Hi32: case Op::Pack64: case Op::Bitcast:
      return true;
    default:
      return false;
  }
}

// `a` holds the operands zero-extended from their types; `t0` is the type of operand 0. The result is masked to `t`.
constexpr uint64_t eval_int(Op op, Type t, uint32_t aux, const uint64_t* a, Type t0) {
  const unsigned w = type_bits(t);
  auto sx = [](uint64_t v, unsigned bits) -> int64_t {
    if (bits >= 64) return static_cast<int64_t>(v);
    const uint64_t m = uint64_t{1} << (bits - 1);
    v &= (m << 1) - 1;
    return static_cast<int64_t>((v ^ m) - m);
  };
  uint64_t r = 0;
  switch (op) {
    case Op::Add: r = a[0] + a[1]; break;
    case Op::Sub: r = a[0] - a[1]; break;
    case Op::Mul: r = a[0] * a[1]; break;
    case Op::MulHiU: r = (a[0] * a[1]) >> 32; break;
    case Op::MulHiS: r = static_cast<uint64_t>((sx(a[0], 32) * sx(a[1], 32)) >> 32); break;
    case Op::And: r = a[0] & a[1]; break;
    case Op::Or: r = a[0] | a[1]; break;
    case Op::Xor: r = a[0] ^ a[1]; break;
    case Op::Not: r = ~a[0]; break;
    case Op::Shl: r = a[0] << (a[1] & (w - 1)); break;
    case Op::LShr: r = (a[0] & type_mask(t)) >> (a[1] & (w - 1)); break;
    case Op::AShr: r = static_cast<uint64_t>(sx(a[0], w) >> (a[1] & (w - 1))); break;
    case Op::UMin: r = a[0] < a[1] ? a[0] : a[1]; break;
    case Op::UMax: r = a[0] > a[1] ? a[0] : a[1]; break;
    case Op::SMin: r = sx(a[0], w) < sx(a[1], w) ? a[0] : a[1]; break;
    case Op::SMax: r = sx(a[0], w) > sx(a[1], w) ? a[0] : a[1]; break;
    case Op::BfeU:
    case Op::BfeS: {
      const unsigned off = static_cast<unsigned>(a[1] & 31);
      const unsigned width = static_cast<unsigned>(a[2] & 31);
      if (width == 0) return 0;
      // Arithmetic shift first for the signed form: bits above bit 31 - off are copies of the sign bit.
      const uint64_t shifted = op == Op::BfeS ? static_cast<uint64_t>(sx(a[0], 32) >> off) : (a[0] & 0xFFFFFFFFu) >> off;
      r = op == Op::BfeS ? static_cast<uint64_t>(sx(shifted, width)) : shifted & ((uint64_t{1} << width) - 1);
      break;
    }
    case Op::ICmp: {
      const unsigned bw = type_bits(t0);
      const uint64_t x = a[0], y = a[1];
      const int64_t sx0 = sx(x, bw), sy = sx(y, bw);
      switch (static_cast<Cmp>(aux)) {
        case Cmp::Eq: r = x == y; break;
        case Cmp::Ne: r = x != y; break;
        case Cmp::Ult: r = x < y; break;
        case Cmp::Ule: r = x <= y; break;
        case Cmp::Ugt: r = x > y; break;
        case Cmp::Uge: r = x >= y; break;
        case Cmp::Slt: r = sx0 < sy; break;
        case Cmp::Sle: r = sx0 <= sy; break;
        case Cmp::Sgt: r = sx0 > sy; break;
        case Cmp::Sge: r = sx0 >= sy; break;
      }
      break;
    }
    case Op::Select: r = (a[0] & 1) != 0 ? a[1] : a[2]; break;
    case Op::ZExt: r = a[0]; break;
    case Op::SExt: r = static_cast<uint64_t>(sx(a[0], type_bits(t0))); break;
    case Op::Trunc: r = a[0]; break;
    case Op::Hi32: r = a[0] >> 32; break;
    case Op::Pack64: r = (a[0] & 0xFFFFFFFFu) | (a[1] << 32); break;
    case Op::Bitcast: r = a[0]; break;  // masking below takes bits 15:0 for F16 and zero-extends back
    default: break;
  }
  return r & type_mask(t);
}

}  // namespace vi::gpu_xlat::ir
