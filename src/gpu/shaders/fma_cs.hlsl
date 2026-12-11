// FP32 FMA throughput kernel.
// Each thread runs 8 independent dependency chains (ILP meant to cover the FMA pipeline latency of an
// Xe2 vector engine; that latency is unverified) x 16 unrolled steps per loop trip = 128 FMA = 256 FLOP per trip.
// x <- x * a + b with a = 0.999999, b = 1e-6 converges to 1.0, so values stay finite and normal (no
// denormal slow paths). The per-thread sum is stored so the work cannot be dead-code eliminated, and the
// trip count comes from a root constant so it cannot be constant-folded.
#include "common.hlsli"

struct Params {
  uint iterations;  // loop trips per thread
  float a;
  float b;
  uint count;       // number of threads that store a result (size of dst in uint32)
  uint4 unused;
};
ConstantBuffer<Params> g : register(b0);
RWByteAddressBuffer dst : register(u0);

[numthreads(VI_CS_GROUP, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
  const float seed = float(dtid.x & 1023) * 1.0e-4f;
  float x0 = seed + 0.0f, x1 = seed + 0.1f, x2 = seed + 0.2f, x3 = seed + 0.3f;
  float x4 = seed + 0.4f, x5 = seed + 0.5f, x6 = seed + 0.6f, x7 = seed + 0.7f;
  const float a = g.a;
  const float b = g.b;
  for (uint it = 0; it < g.iterations; ++it) {
    [unroll] for (uint k = 0; k < 16; ++k) {
      x0 = mad(x0, a, b); x1 = mad(x1, a, b); x2 = mad(x2, a, b); x3 = mad(x3, a, b);
      x4 = mad(x4, a, b); x5 = mad(x5, a, b); x6 = mad(x6, a, b); x7 = mad(x7, a, b);
    }
  }
  if (dtid.x < g.count) {
    dst.Store(dtid.x * 4, asuint(((x0 + x1) + (x2 + x3)) + ((x4 + x5) + (x6 + x7))));
  }
}
