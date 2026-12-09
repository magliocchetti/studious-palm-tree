// Fill / transform kernel (correctness workhorse for UMA allocator tests).
//   mode 0 (fill):      dst[i] = i      * mul + add
//   mode 1 (transform): dst[i] = src[i] * mul + add      (uint32 wrap-around arithmetic, exact)
// for i in [base, count). `base` lets the host cover >16.7M elements with several dispatches (a 1D
// dispatch is limited to 65535 groups x 256 threads).
#include "common.hlsli"

struct Params {
  uint count;  // total number of uint32 elements (exclusive upper bound for i)
  uint mul;
  uint add;
  uint mode;
  uint base;   // first element handled by this dispatch
  uint unused0;
  uint unused1;
  uint unused2;
};
ConstantBuffer<Params> g : register(b0);
ByteAddressBuffer src : register(t0);
RWByteAddressBuffer dst : register(u0);

[numthreads(VI_CS_GROUP, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
  const uint i = g.base + dtid.x;
  if (i >= g.count || i < g.base) return;  // second test guards uint wrap of base + dtid.x
  const uint v = (g.mode == 0) ? i : src.Load(i * 4);
  dst.Store(i * 4, v * g.mul + g.add);
}
