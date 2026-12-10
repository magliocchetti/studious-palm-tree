// [WaveSize(32)] (SM 6.6): the B2 backend needs RDNA2 wave32 ballot / readlane semantics, so it must know
// whether this attribute is accepted (PSO creation) and honoured (every lane observes WaveGetLaneCount() == 32).
#include "wave_body.hlsli"

[WaveSize(32)]
[numthreads(VI_WAVE_PROBE_GROUP, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
  wave_probe_body(dtid.x);
}
