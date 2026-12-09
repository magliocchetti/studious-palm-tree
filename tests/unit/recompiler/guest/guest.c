/* Synthetic, integer-only "guest" functions for the vi_recomp CFG / lifter differential tests.
 * Built as guest_dll (cl /O2, baseline x86-64 ISA, no /arch:AVX2, /GS- so no security-cookie calls).
 * Exported with C linkage; the test loads the DLL for native reference results and compares them with
 * the lifted C++ produced by `vi_recomp lift` from the very same DLL file. */
#include <stddef.h>
#include <stdint.h>

#define GUEST_API __declspec(dllexport)
#define GUEST_NOINLINE __declspec(noinline)

GUEST_API GUEST_NOINLINE uint64_t guest_gcd(uint64_t a, uint64_t b) {
  while (b != 0) {
    uint64_t t = a % b;
    a = b;
    b = t;
  }
  return a;
}

GUEST_API GUEST_NOINLINE uint64_t guest_fib_iter(uint32_t n) {
  uint64_t a = 0, b = 1;
  for (uint32_t i = 0; i < n; ++i) {
    uint64_t t = a + b;
    a = b;
    b = t;
  }
  return a;
}

GUEST_API GUEST_NOINLINE uint32_t guest_popcount_loop(uint64_t x) {
  uint32_t c = 0;
  while (x) {
    x &= x - 1;
    ++c;
  }
  return c;
}

GUEST_API GUEST_NOINLINE uint32_t guest_collatz_steps(uint64_t n) {
  uint32_t steps = 0;
  while (n > 1) {
    n = (n & 1) ? 3 * n + 1 : n >> 1;
    ++steps;
  }
  return steps;
}

/* Dense switch with non-trivial case bodies so MSVC emits an indirect jump table (not a value table). */
GUEST_API GUEST_NOINLINE int32_t guest_dense_switch(uint32_t sel, int32_t x) {
  switch (sel) {
    case 0: return x * 3 + 1;
    case 1: return x ^ 0x5A5A;
    case 2: return (x << 3) - x;
    case 3: return x / 7;
    case 4: return x % 11 - 3;
    case 5: return (x >> 2) | 0x100;
    case 6: return -x + 42;
    case 7: return x * x - 5;
    case 8: return (int32_t)((uint32_t)x >> 5) + 9;
    case 9: return x & 0x0F0F;
    case 10: return ~x * 2;
    case 11: return x + (x >> 31);
    default: return -1;
  }
}

/* Serial dependency chain (rotate/xor/add) keeps the loop scalar. */
GUEST_API GUEST_NOINLINE uint32_t guest_checksum(const uint8_t* p, size_t n) {
  uint32_t h = 0x811C9DC5u;
  for (size_t i = 0; i < n; ++i) {
    h = (h << 5) | (h >> 27);
    h ^= p[i];
    h += (uint32_t)i;
  }
  return h;
}

GUEST_API GUEST_NOINLINE uint64_t guest_factorial(uint32_t n) {
  if (n <= 1) return 1;
  return (uint64_t)n * guest_factorial(n - 1);
}

GUEST_API GUEST_NOINLINE uint32_t guest_bubble_sort(uint64_t seed) {
  uint32_t a[16];
  uint64_t s = seed;
  for (int i = 0; i < 16; ++i) {
    s = s * 6364136223846793005ull + 1442695040888963407ull;
    a[i] = (uint32_t)(s >> 33);
  }
  for (int i = 0; i < 15; ++i) {
    for (int j = 0; j < 15 - i; ++j) {
      if (a[j] > a[j + 1]) {
        uint32_t t = a[j];
        a[j] = a[j + 1];
        a[j + 1] = t;
      }
    }
  }
  uint32_t h = 0;
  for (int i = 0; i < 16; ++i) h = h * 31u + a[i];
  return h;
}

/* Direct calls across lifted functions (and possibly a tail call). */
GUEST_API GUEST_NOINLINE uint64_t guest_gcd3(uint64_t a, uint64_t b, uint64_t c) {
  return guest_gcd(guest_gcd(a, b), c);
}

/* Six arguments: the 5th/6th live on the guest stack at [rsp+0x28]/[rsp+0x30] on entry. */
GUEST_API GUEST_NOINLINE int64_t guest_mix6(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f) {
  int64_t r = a * 7 - b;
  r ^= c << 3;
  r += d * e;
  r -= f / 3;
  return r;
}

/* Floating point on purpose: uses SSE registers, which the lifter must reject with a diagnostic. */
GUEST_API GUEST_NOINLINE double guest_float_mix(double x, double y) {
  return x * 0.5 + y * 1.25 - x * y;
}
