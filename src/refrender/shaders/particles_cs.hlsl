// Particles: each thread computes one particle's position on its orbit (pure function of seed, id and path t),
// projects it with this frame's camera and adds 1 to an R32_UINT density texture at the internal extent.
// Integer atomics commute, so the result is independent of thread scheduling (bit-exact between runs).
// clear_main zeroes the texture first (same file, separate entry point).
#include "common.hlsli"

struct ParticleConstants {
  uint count;
  uint seed;
  uint density_uav;
  uint width;
  uint height;
  uint pad0;
  uint pad1;
  uint pad2;
  uint4 pad3;
  uint4 pad4;
};
ConstantBuffer<ParticleConstants> g_pc : register(b0);

[numthreads(8, 8, 1)]
void clear_main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_pc.width || id.y >= g_pc.height) return;
  RWTexture2D<uint> density = ResourceDescriptorHeap[g_pc.density_uav];
  density[id.xy] = 0u;
}

[numthreads(256, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_pc.count) return;
  uint h = vi_hash((g_pc.seed * 0x9e3779b9u) ^ vi_hash(id.x + 0x632be5abu));
  const float r = 5.0 + 4.0 * vi_unit(h);
  h = vi_hash(h);
  const float y = (vi_unit(h) * 2.0 - 1.0) * 1.5;
  h = vi_hash(h);
  const float a0 = 6.28318530718 * vi_unit(h);
  h = vi_hash(h);
  const float turns = 1.0 + floor(vi_unit(h) * 3.0);
  const float a = a0 + 6.28318530718 * turns * g_frame.params.x;

  const float4 clip = mul(g_frame.view_proj, float4(r * cos(a), y, r * sin(a), 1.0));
  if (clip.w <= 0.0) return;
  const float2 ndc = clip.xy / clip.w;
  const float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
  if (any(uv < 0.0) || any(uv >= 1.0)) return;
  const uint2 size = uint2(g_pc.width, g_pc.height);
  const uint2 p = min(uint2(uv * float2(size)), size - 1u);
  RWTexture2D<uint> density = ResourceDescriptorHeap[g_pc.density_uav];
  InterlockedAdd(density[p], 1u);
}
