// Buffer copy bandwidth kernel: 16-byte (uint4) grid-stride copy. Adjacent lanes touch adjacent 16-byte
// chunks, so each wave moves one contiguous run of 16 bytes per lane per iteration (whole cache lines).
#include "common.hlsli"

struct Params {
  uint count16;  // number of 16-byte elements to copy
  uint stride;   // total threads in the dispatch (grid stride, in elements)
  uint unused0;
  uint unused1;
  uint4 unused;
};
ConstantBuffer<Params> g : register(b0);
ByteAddressBuffer src : register(t0);
RWByteAddressBuffer dst : register(u0);

[numthreads(VI_CS_GROUP, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
  for (uint i = dtid.x; i < g.count16; i += g.stride) {
    dst.Store4(i * 16, src.Load4(i * 16));
  }
}
