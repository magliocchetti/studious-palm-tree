// No WaveSize attribute: the driver chooses the wave width (16 or 32 on Xe2).
#include "wave_body.hlsli"

[numthreads(VI_WAVE_PROBE_GROUP, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
  wave_probe_body(dtid.x);
}
