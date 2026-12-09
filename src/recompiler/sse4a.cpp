// SSE4a EXTRQ / INSERTQ reference models (see sse4a.h for the APM-derived rules).
#include "vi/recomp/sse4a.h"

#include <intrin.h>

namespace vi::recomp::sse4a {
namespace {

unsigned field_length(unsigned raw) {
  const unsigned len = raw & 0x3Fu;
  return len == 0 ? 64u : len;  // length 0 encodes a 64-bit field
}
uint64_t low_mask(unsigned len) { return len >= 64 ? ~0ull : ((1ull << len) - 1); }

}  // namespace

bool is_defined(unsigned length, unsigned index) { return field_length(length) + (index & 0x3Fu) <= 64; }

U128 extrq(U128 dst, unsigned length, unsigned index) {
  const unsigned len = field_length(length);
  const unsigned idx = index & 0x3Fu;  // < 64, so the shift is well defined
  dst.lo = (dst.lo >> idx) & low_mask(len);
  return dst;  // dst.hi: architecturally undefined -> preserved
}

U128 extrq_reg(U128 dst, U128 src) {
  return extrq(dst, static_cast<unsigned>(src.lo & 0x3F), static_cast<unsigned>((src.lo >> 8) & 0x3F));
}

U128 insertq(U128 dst, U128 src, unsigned length, unsigned index) {
  const unsigned len = field_length(length);
  const unsigned idx = index & 0x3Fu;
  const uint64_t m = low_mask(len);
  // `m << idx` / `field << idx` silently drop bits above 63 (the model-defined idx+len > 64 behavior).
  dst.lo = (dst.lo & ~(m << idx)) | ((src.lo & m) << idx);
  return dst;
}

U128 insertq_reg(U128 dst, U128 src) {
  return insertq(dst, src, static_cast<unsigned>(src.hi & 0x3F), static_cast<unsigned>((src.hi >> 8) & 0x3F));
}

bool host_has_sse4a() {
  int r[4] = {};
  __cpuid(r, static_cast<int>(0x80000000u));
  if (static_cast<unsigned>(r[0]) < 0x80000001u) return false;
  __cpuid(r, static_cast<int>(0x80000001u));
  return (static_cast<unsigned>(r[2]) >> 6) & 1u;
}

}  // namespace vi::recomp::sse4a
