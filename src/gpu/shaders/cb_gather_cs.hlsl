// Reads 16 uint32 values from a root CBV (b1, e.g. a per-frame ring allocation) and writes them to
// dst[out_base .. out_base + 15]. Used to prove ring-allocated constants are what the GPU actually saw.
#include "common.hlsli"

struct Params {
  uint out_base;  // first uint32 element in dst
  uint dst_count; // total uint32 elements in dst (bounds guard)
  uint unused0;
  uint unused1;
  uint4 unused;
};
struct FrameData {
  uint4 values[4];
};
ConstantBuffer<Params> g : register(b0);
ConstantBuffer<FrameData> frame : register(b1);
RWByteAddressBuffer dst : register(u0);

[numthreads(16, 1, 1)]
void main(uint gi : SV_GroupIndex) {
  const uint idx = g.out_base + gi;
  if (idx >= g.dst_count) return;
  const uint4 row = frame.values[gi >> 2];
  const uint c = gi & 3;
  const uint v = (c == 0) ? row.x : (c == 1) ? row.y : (c == 2) ? row.z : row.w;
  dst.Store(idx * 4, v);
}
