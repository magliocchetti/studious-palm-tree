// f16 NaN propagation (Track B2 open question: how RDNA2 half-precision NaN results map onto DXIL on Xe2).
// Compiled with -enable-16bit-types (SM 6.2+ native float16_t); the host creates the PSO only when
// D3D12_OPTIONS4.Native16BitShaderOpsSupported is TRUE. Observation only: nothing asserts a behaviour.
//
// b0 inputs (low 16 bits of each constant, IEEE-754 binary16 bit patterns):
//   c0 = 0x7E00 quiet NaN     c1 = 0x3C00 1.0      c2 = 0x0000 +0.0     c3 = 0x7E55 quiet NaN with payload
//   c4 = 0x7C01 signaling NaN c5 = 0x7C00 +inf     c6 = 0x0001 smallest f16 denormal   c7 = 0x7BFF 65504 (max)
// Output (one uint32 each; f16 results zero-extended, f32 results raw):
//   [0] qnan + 1        [1] qnan * 0        [2] min(qnan, 1)   [3] min(1, qnan)   [4] max(qnan, 1)
//   [5] max(1, qnan)    [6] payload_nan + 0 [7] snan + 0       [8] inf - inf      [9] (qnan != qnan) ? 1 : 0
//   [10] 65504 * 2 (overflow)               [11] min_denorm16 * 1
//   f32 reference (operands converted from the f16 inputs):
//   [12] (float)qnan bits  [13] min((float)qnan, 1.0f)  [14] max((float)qnan, 1.0f)  [15] (float)inf - (float)inf
// `precise` keeps DXC from emitting fast-math flags (which would let a compiler assume no NaNs).
#include "probe_common.hlsli"

float16_t h(uint bits) { return asfloat16((uint16_t)(bits & 0xFFFFu)); }
uint hb(float16_t x) { return (uint)asuint16(x); }

[numthreads(1, 1, 1)]
void main() {
  const float16_t qnan = h(g.c0);
  const float16_t one = h(g.c1);
  const float16_t zero = h(g.c2);
  const float16_t pnan = h(g.c3);
  const float16_t snan = h(g.c4);
  const float16_t inf = h(g.c5);
  const float16_t dmin = h(g.c6);
  const float16_t hmax = h(g.c7);

  precise float16_t r0 = qnan + one;
  precise float16_t r1 = qnan * zero;
  precise float16_t r2 = min(qnan, one);
  precise float16_t r3 = min(one, qnan);
  precise float16_t r4 = max(qnan, one);
  precise float16_t r5 = max(one, qnan);
  precise float16_t r6 = pnan + zero;
  precise float16_t r7 = snan + zero;
  precise float16_t r8 = inf - inf;
  precise float16_t r10 = hmax * (one + one);
  precise float16_t r11 = dmin * one;
  precise float f_qnan = (float)qnan;
  precise float f_one = (float)one;
  precise float f_inf = (float)inf;
  precise float r13 = min(f_qnan, f_one);
  precise float r14 = max(f_qnan, f_one);
  precise float r15 = f_inf - f_inf;
  precise bool ne = qnan != qnan;

  dst.Store(0, hb(r0));
  dst.Store(4, hb(r1));
  dst.Store(8, hb(r2));
  dst.Store(12, hb(r3));
  dst.Store(16, hb(r4));
  dst.Store(20, hb(r5));
  dst.Store(24, hb(r6));
  dst.Store(28, hb(r7));
  dst.Store(32, hb(r8));
  dst.Store(36, ne ? 1u : 0u);
  dst.Store(40, hb(r10));
  dst.Store(44, hb(r11));
  dst.Store(48, asuint(f_qnan));
  dst.Store(52, asuint(r13));
  dst.Store(56, asuint(r14));
  dst.Store(60, asuint(r15));
}
