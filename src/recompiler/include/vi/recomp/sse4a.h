#pragma once
// SSE4a bridging on an Intel host (Lunar Lake has no SSE4a: CPUID 0x80000001:ECX[6] = 0, so EXTRQ /
// INSERTQ raise #UD).
//
// Reference models follow the AMD64 Architecture Programmer's Manual (Vol. 4, EXTRQ / INSERTQ):
//   EXTRQ  xmm1, imm8(len), imm8(idx)        66 0F 78 /0 ib ib
//   EXTRQ  xmm1, xmm2                        66 0F 79 /r   len = xmm2[5:0],   idx = xmm2[13:8]
//   INSERTQ xmm1, xmm2, imm8(len), imm8(idx) F2 0F 78 /r ib ib
//   INSERTQ xmm1, xmm2                       F2 0F 79 /r   len = xmm2[69:64], idx = xmm2[77:72]
// The first immediate byte is the field length and the second the bit index (both use bits [5:0]).
// * A field length of 0 means 64 bits.
// * Only the low quadword participates. EXTRQ: dst[len-1:0] = dst[idx+len-1:idx], dst[63:len] = 0.
//   INSERTQ: dst[idx+len-1:idx] = src[len-1:0], other low-quadword bits of dst unchanged.
// * The upper quadword of the destination is architecturally UNDEFINED after both instructions; this
//   model (and the VEH emulation) preserves it unchanged.
// * idx + len > 64 is UNDEFINED in the APM. Model-defined behavior: EXTRQ reads bits above 63 as 0;
//   INSERTQ drops source bits that would land above bit 63. Tests only compare defined inputs against
//   an independent bit-by-bit model.
#include <cstddef>
#include <cstdint>

namespace vi::recomp::sse4a {

struct U128 {
  uint64_t lo = 0;
  uint64_t hi = 0;
  bool operator==(const U128&) const = default;
};

U128 extrq(U128 dst, unsigned length, unsigned index);
U128 extrq_reg(U128 dst, U128 src);
U128 insertq(U128 dst, U128 src, unsigned length, unsigned index);
U128 insertq_reg(U128 dst, U128 src);
// True if (len == 0 ? 64 : len) + idx <= 64 (fields taken from bits [5:0]).
bool is_defined(unsigned length, unsigned index);

bool host_has_sse4a();  // CPUID 0x80000001:ECX[6]

// Vectored-exception bridge: on EXCEPTION_ILLEGAL_INSTRUCTION whose RIP lies inside a registered site
// range, decode the instruction with Zydis; if it is EXTRQ/INSERTQ, emulate it on CONTEXT.Xmm*, advance
// RIP and continue. Anything else is passed on (EXCEPTION_CONTINUE_SEARCH).
class VehBridge {
 public:
  static bool install();    // idempotent, reference counted
  static void uninstall();  // removes the handler when the last reference is dropped
  static bool installed();
  static void register_site(const void* begin, size_t size);
  static void unregister_site(const void* begin);
  static uint64_t emulated_count();
  static uint64_t declined_count();  // #UD at a registered site that could not be emulated
};

}  // namespace vi::recomp::sse4a
