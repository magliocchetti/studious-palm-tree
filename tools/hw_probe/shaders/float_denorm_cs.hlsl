// f32 denormal behaviour. Compiled twice from this one source (tools/hw_probe/CMakeLists.txt): with
// `-denorm preserve` and with `-denorm ftz` (DXC option: "select denormal value options (any, preserve, ftz)").
// The host compares the two outputs; nothing here asserts which behaviour the hardware has (observation only).
//
// b0 inputs (IEEE-754 binary32 bit patterns):
//   c0 = 0x00800000  FLT_MIN (smallest normal)     c1 = 0x3F000000  0.5
//   c2 = 0x00000001  smallest denormal             c3 = 0x3F800000  1.0
//   c4 = 0x007FFFFF  largest denormal              c5 = 0x00000000  +0.0
// Output (one uint32 each, raw result bits):
//   [0] FLT_MIN * 0.5          denormal produced by a multiply   (0x00400000 preserved, 0 flushed)
//   [1] min_denorm * 1.0       denormal input to a multiply      (0x00000001 preserved, 0 flushed)
//   [2] min_denorm + min_denorm                                  (0x00000002 preserved, 0 flushed)
//   [3] max_denorm + 0.0       denormal input to an add          (0x007FFFFF preserved, 0 flushed)
//   [4] mad(max_denorm, 1.0, 0.0)                                (0x007FFFFF preserved, 0 flushed)
//   [5] min_denorm > 0.0 ? 1 : 0   compare of a denormal input   (1 preserved, 0 flushed)
//   [6] FLT_MIN - FLT_MIN * 0.5  denormal produced by a subtract (0x00400000 preserved; 0x00800000 when the
//       denormal product is flushed first, 0 when only the result is flushed)
// `precise` keeps DXC from emitting fast-math flags on these operations.
#include "probe_common.hlsli"

[numthreads(1, 1, 1)]
void main() {
  const float flt_min = asfloat(g.c0);
  const float half_ = asfloat(g.c1);
  const float dmin = asfloat(g.c2);
  const float one = asfloat(g.c3);
  const float dmax = asfloat(g.c4);
  const float zero = asfloat(g.c5);

  precise float r0 = flt_min * half_;
  precise float r1 = dmin * one;
  precise float r2 = dmin + dmin;
  precise float r3 = dmax + zero;
  precise float r4 = mad(dmax, one, zero);
  precise float r6 = flt_min - flt_min * half_;
  precise bool gt = dmin > zero;
  dst.Store(0, asuint(r0));
  dst.Store(4, asuint(r1));
  dst.Store(8, asuint(r2));
  dst.Store(12, asuint(r3));
  dst.Store(16, asuint(r4));
  dst.Store(20, gt ? 1u : 0u);
  dst.Store(24, asuint(r6));
}
