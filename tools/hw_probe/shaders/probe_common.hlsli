// Shared declarations for the hw_probe phase1 kernels (tools/hw_probe/phase1.cpp).
//
// Root signature: vi::gpu::create_compute_root_signature (src/gpu/kernels.cpp), the layout every built-in
// vi_gpu kernel uses:
//   [0] 8 x 32-bit root constants  -> b0, space0
//   [1] root SRV (raw buffer)      -> t0, space0   (unused here; bound to a null buffer by vi::gpu::bind_compute)
//   [2] root UAV (raw buffer)      -> u0, space0
//   [3] root CBV                   -> b1, space0   (unused here)
// Root descriptors carry no size, so the hardware does NOT bounds-check them: every kernel guards its own
// indices against the sizes passed in b0.
//
// Inputs come from root constants so neither DXC nor the driver compiler can constant-fold the probed
// operations: the observed bits are what the GPU computed.
#ifndef VI_PROBE_COMMON_HLSLI
#define VI_PROBE_COMMON_HLSLI

struct ProbeParams {
  uint c0;
  uint c1;
  uint c2;
  uint c3;
  uint c4;
  uint c5;
  uint c6;
  uint c7;
};
ConstantBuffer<ProbeParams> g : register(b0);
RWByteAddressBuffer dst : register(u0);

#endif
