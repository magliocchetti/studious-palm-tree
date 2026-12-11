#pragma once
// Shared helpers for the vi_isa_bridge tests: guest path, the standard import policy, a seeded generator and the
// reference models the bridged guest is compared against.
#include <immintrin.h>

#include <cstdint>
#include <cstring>
#include <string>

#include "vi/core/test.h"
#include "vi/isa_bridge/guest_module.h"
#include "vi/recomp/patcher.h"

namespace bt {

inline const std::string kGuest = VI_BRIDGE_GUEST_PATH;

inline int64_t hle_add_impl(int64_t a, int64_t b) { return a + b; }

// HLE: hle_add only (hle_missing stays unresolved). Host allow-list: what bridge_guest imports from the OS.
inline vi::isa_bridge::LoadOptions standard_options(const vi::isa_bridge::HleRegistry* hle) {
  vi::isa_bridge::LoadOptions o;
  o.hle = hle;
  o.host_exports = {{"kernel32.dll", "QueryPerformanceCounter"},
                    {"kernel32.dll", "RaiseException"},
                    {"ntdll.dll", "__C_specific_handler"}};
  return o;
}

inline vi::isa_bridge::HleRegistry standard_hle() {
  vi::isa_bridge::HleRegistry r;
  r.add("vi_hle_test.dll", "hle_add", reinterpret_cast<const void*>(&hle_add_impl));
  return r;
}

inline vi::isa_bridge::GuestModule load_or_fail(const vi::isa_bridge::LoadOptions& o) {
  auto m = vi::isa_bridge::GuestModule::load(kGuest, o);
  if (!m) {
    ::vi::test::report_failure(__FILE__, __LINE__, "load failed: " + m.error().message + " at " +
                                                       vi::recomp::hex_addr(m.error().offset));
    throw ::vi::test::Failure{};
  }
  return std::move(*m);
}

struct SplitMix64 {
  uint64_t s;
  uint64_t next() {
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
};

// IeeeDeterministic model (patcher.h): rcp(x) = fl(1/x), rsqrt(x) = fl(1/fl(sqrt(x))) under kTempMxcsr. The
// floating-point environment is marked as accessed (and the operands pass through memory) so the compiler keeps the
// arithmetic between the two _mm_setcsr calls.
#pragma float_control(precise, on, push)
#pragma fenv_access(on)
__declspec(noinline) inline __m128 model_rcp(__m128 x, bool rsqrt) {
  float lanes[4];
  _mm_storeu_ps(lanes, x);
  volatile float vin[4] = {lanes[0], lanes[1], lanes[2], lanes[3]};
  const unsigned saved = _mm_getcsr();
  _mm_setcsr(vi::recomp::kTempMxcsr);
  const __m128 v = _mm_setr_ps(vin[0], vin[1], vin[2], vin[3]);
  const __m128 one = _mm_set1_ps(1.0f);
  _mm_storeu_ps(lanes, rsqrt ? _mm_div_ps(one, _mm_sqrt_ps(v)) : _mm_div_ps(one, v));
  volatile float vout[4] = {lanes[0], lanes[1], lanes[2], lanes[3]};
  _mm_setcsr(saved);
  return _mm_setr_ps(vout[0], vout[1], vout[2], vout[3]);
}
#pragma fenv_access(off)
#pragma float_control(pop)

inline uint32_t bits(float f) {
  uint32_t u;
  std::memcpy(&u, &f, 4);
  return u;
}

// A float drawn from interesting classes: ordinary values, +-0, denormals, infinities, NaNs, negatives, huge/tiny.
inline float interesting_float(SplitMix64& g) {
  const uint64_t r = g.next();
  uint32_t u = static_cast<uint32_t>(r >> 32);
  switch (r % 10) {
    case 0: u &= 0x80000000u; break;                           // +-0
    case 1: u &= 0x807FFFFFu; break;                           // denormal
    case 2: u = (u & 0x80000000u) | 0x7F800000u; break;        // +-inf
    case 3: u |= 0x7F800001u; break;                           // NaN
    case 4: u = (u & 0x807FFFFFu) | 0x00800000u; break;        // smallest normal binade
    case 5: u = (u & 0x807FFFFFu) | 0x7E800000u; break;        // huge (1/x underflows)
    default: u = (u & 0x81FFFFFFu) | 0x3E000000u; break;       // ordinary magnitudes
  }
  float f;
  std::memcpy(&f, &u, 4);
  return f;
}

}  // namespace bt
