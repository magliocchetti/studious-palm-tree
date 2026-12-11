#pragma once
// IEEE-754 binary16 <-> binary32 bit conversions (round to nearest, ties to even), shared by the semantics (f16
// inline constants) and the interpreter (V_CVT_F16_F32 / V_CVT_F32_F16 / V_MUL_F16), and the B2 NaN rule (ir.h) the
// interpreter applies to FAdd / FSub / FMul / Fma / FFloor; the HLSL backend emits the same rule (vi_nan32 /
// vi_nan16 in hlsl_emitter.cpp).
#include <bit>
#include <cstdint>

namespace vi::gpu_xlat::fp {

constexpr uint16_t f32_to_f16(uint32_t x) {
  const uint32_t sign = (x >> 16) & 0x8000u;
  const uint32_t exp = (x >> 23) & 0xFFu;
  const uint32_t mant = x & 0x7FFFFFu;
  if (exp == 0xFFu) return static_cast<uint16_t>(sign | 0x7C00u | (mant != 0 ? 0x200u | (mant >> 13) : 0u));
  const int e = static_cast<int>(exp) - 127 + 15;
  if (e >= 0x1F) return static_cast<uint16_t>(sign | 0x7C00u);
  uint32_t k;
  uint32_t rem;
  uint32_t half;
  if (e <= 0) {  // binary16 subnormal: count units of 2^-24
    if (exp == 0) return static_cast<uint16_t>(sign);  // binary32 zero / subnormal is far below 2^-25
    const uint32_t shift = static_cast<uint32_t>(14 - e);
    if (shift > 24) return static_cast<uint16_t>(sign);
    const uint32_t m = mant | 0x800000u;
    k = m >> shift;
    rem = m & ((1u << shift) - 1u);
    half = 1u << (shift - 1u);
  } else {
    k = (static_cast<uint32_t>(e) << 10) | (mant >> 13);
    rem = mant & 0x1FFFu;
    half = 0x1000u;
  }
  if (rem > half || (rem == half && (k & 1u) != 0)) ++k;  // a carry into the exponent is the correct result
  return static_cast<uint16_t>(sign | k);
}

constexpr uint32_t f16_to_f32(uint16_t h) {
  const uint32_t sign = (uint32_t{h} & 0x8000u) << 16;
  uint32_t exp = (h >> 10) & 0x1Fu;
  uint32_t mant = h & 0x3FFu;
  if (exp == 0x1F) return sign | 0x7F800000u | (mant << 13);
  if (exp == 0) {
    if (mant == 0) return sign;
    exp = 1;  // normalise the subnormal
    while ((mant & 0x400u) == 0) {
      mant <<= 1;
      --exp;
    }
    mant &= 0x3FFu;
  }
  return sign | ((exp + 127u - 15u) << 23) | (mant << 13);
}

constexpr bool is_nan32(uint32_t b) { return (b & 0x7F800000u) == 0x7F800000u && (b & 0x7FFFFFu) != 0; }
constexpr bool is_nan16(uint32_t h) { return (h & 0x7C00u) == 0x7C00u && (h & 0x3FFu) != 0; }

// B2 NaN rule: when the result `r` of an arithmetic operation on (a, b, c) is a NaN, it becomes the first NaN operand
// with its quiet bit set, or the default NaN when no operand is a NaN (an invalid operation such as inf - inf).
// Unused operands are passed as 0.
constexpr uint32_t kDefaultNan32 = 0xFFC00000u;
constexpr uint32_t kDefaultNan16 = 0xFE00u;
constexpr uint32_t nan_result32(uint32_t r, uint32_t a, uint32_t b, uint32_t c) {
  if (!is_nan32(r)) return r;
  if (is_nan32(a)) return a | 0x400000u;
  if (is_nan32(b)) return b | 0x400000u;
  if (is_nan32(c)) return c | 0x400000u;
  return kDefaultNan32;
}
constexpr uint32_t nan_result16(uint32_t r, uint32_t a, uint32_t b) {
  if (!is_nan16(r)) return r;
  if (is_nan16(a)) return a | 0x200u;
  if (is_nan16(b)) return b | 0x200u;
  return kDefaultNan16;
}

static_assert(nan_result32(0x7FC00000u, 0x7F800001u, 0x7FC00002u, 0) == 0x7FC00001u);  // first NaN, quieted
static_assert(nan_result32(0x7FC00000u, 0x3F800000u, 0xFF800002u, 0) == 0xFFC00002u);
static_assert(nan_result32(0x7FC00000u, 0x7F800000u, 0xFF800000u, 0) == kDefaultNan32);  // inf + -inf
static_assert(nan_result32(0x3F800000u, 0x3F800000u, 0, 0) == 0x3F800000u);
static_assert(nan_result16(0x7E00u, 0x7C01u, 0x3C00u) == 0x7E01u);
static_assert(f32_to_f16(0x3F800000u) == 0x3C00u);  // 1.0
static_assert(f32_to_f16(0x38800000u) == 0x0400u);  // 2^-14, smallest normal
static_assert(f32_to_f16(0x33800000u) == 0x0001u);  // 2^-24, smallest subnormal
static_assert(f16_to_f32(0x0001u) == 0x33800000u);
static_assert(f16_to_f32(0xC000u) == 0xC0000000u);  // -2.0

}  // namespace vi::gpu_xlat::fp
