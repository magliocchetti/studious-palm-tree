// Variable groupshared round trip (SM 6.10, [GroupSharedLimit], microsoft hlsl-specs
// proposals/0049-variable-groupshared-memory.md:11,52-55,127-138). The including file defines VI_GS_BYTES:
// both the attribute value and the static groupshared usage, so the shader uses exactly what it declares.
// Without the attribute DXIL validation keeps the legacy 32 KiB limit (:112-114); the runtime may reject a PSO
// whose static usage exceeds the device's MaxGroupSharedMemoryPerGroupCS (:115-118, :157), so the host
// dispatches only a variant whose VI_GS_BYTES is <= the reported limit; for a larger one it only attempts the
// PSO creation and records the HRESULT.
//
// One group of VI_GS_THREADS threads: every thread fills a strided slice of the scratch array with a
// seed-dependent pattern, the group synchronises, then every thread copies the array out in REVERSED order
// (word j of the output = word N-1-j of the scratch), so each word crosses threads through groupshared.
// b0: c0 = seed. The UAV holds VI_GS_BYTES bytes.
#include "probe_common.hlsli"

#ifndef VI_GS_BYTES
#error "define VI_GS_BYTES before including gs_body.hlsli"
#endif
#define VI_GS_WORDS (VI_GS_BYTES / 4)
#define VI_GS_THREADS 256

groupshared uint g_scratch[VI_GS_WORDS];

[GroupSharedLimit(VI_GS_BYTES)]
[numthreads(VI_GS_THREADS, 1, 1)]
void main(uint3 gtid : SV_GroupThreadID) {
  for (uint i = gtid.x; i < VI_GS_WORDS; i += VI_GS_THREADS) g_scratch[i] = (i * 2654435761u) ^ g.c0;
  GroupMemoryBarrierWithGroupSync();
  for (uint j = gtid.x; j < VI_GS_WORDS; j += VI_GS_THREADS) dst.Store(j * 4, g_scratch[VI_GS_WORDS - 1 - j]);
}
