// Wave-size probe body, shared by wave_lanes_cs.hlsl (no attribute: the driver picks the SIMD width) and
// wave32_cs.hlsl ([WaveSize(32)], SM 6.6). The Arc 140V reports WaveLaneCountMin/Max = 16/32
// (config/hardware_profile.json:1066-1067), so without the attribute either width is legal.
//
// b0: c0 = number of threads dispatched (the UAV holds 2 uint32 per thread).
// Output per thread i: dst[8*i] = WaveGetLaneCount(), dst[8*i + 4] = WaveGetLaneIndex().
#include "probe_common.hlsli"

#define VI_WAVE_PROBE_GROUP 64

void wave_probe_body(uint i) {
  if (i >= g.c0) return;
  dst.Store(i * 8, WaveGetLaneCount());
  dst.Store(i * 8 + 4, WaveGetLaneIndex());
}
