// Shared declarations for VI built-in kernels.
//
// Compute root signature (built in kernels.cpp, vi::gpu::create_compute_root_signature):
//   [0] 8 x 32-bit root constants  -> b0, space0
//   [1] root SRV (raw buffer)      -> t0, space0
//   [2] root UAV (raw buffer)      -> u0, space0
//   [3] root CBV                   -> b1, space0
// Root descriptors carry only a GPU virtual address (no size), so the hardware performs NO bounds
// checking on them: every kernel must guard its own indices against the sizes passed in b0.
//
// Root-constant structs must be exactly 8 dwords and use scalars/uint4 only (cbuffer arrays pad
// every element to 16 bytes, which would overflow the 8 root constants).
#ifndef VI_COMMON_HLSLI
#define VI_COMMON_HLSLI

#define VI_CS_GROUP 256

#endif
