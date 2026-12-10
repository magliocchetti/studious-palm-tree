// Lambert shading plus a shading_iterations integer-hash noise loop (the GPU cost knob). Writes colour (alpha 1 =
// geometry; the clear value 0 marks background) and R16G16_FLOAT motion = previous uv - current uv.
//
// pso_cache=cold recompiles this file at run time (shader_runtime.cpp) with VI_RUNTIME_COMPILE (common.hlsli is
// prepended instead of #included) and a random VI_SALT. salt_probe is a root constant that is always 0xFFFFFFFF
// and VI_SALT is never 0xFFFFFFFF, so the salted branch is never taken - but the compiler cannot prove it, so every
// salt produces different DXIL and therefore misses every shader cache. The image is unchanged.
#ifndef VI_RUNTIME_COMPILE
#include "common.hlsli"
#endif
#ifndef VI_SALT
#define VI_SALT 0u
#endif

ConstantBuffer<SceneConstants> g_scene : register(b0);

struct SceneOutput {
  float4 color : SV_Target0;
  float2 motion : SV_Target1;
};

SceneOutput main(SceneVaryings i) {
  const float3 n = normalize(i.normal);
  const float ndl = saturate(dot(n, -g_frame.light_dir.xyz));
  const float3 base = i.color * (0.15 + 0.85 * ndl);

  uint h = vi_hash(asuint(i.world.x * 64.0) ^ vi_hash(asuint(i.world.y * 64.0) ^ vi_hash(asuint(i.world.z * 64.0))));
  float acc = 0.0;
  for (uint k = 0; k < g_scene.shading_iterations; ++k) {
    h = vi_hash(h + k);
    acc += vi_unit(h);
  }
  const float noise = acc / float(max(g_scene.shading_iterations, 1u));
  float3 c = base * (0.85 + 0.3 * noise);
  if (g_scene.salt_probe == VI_SALT) {
    c += 1.0e-3;
  }

  SceneOutput o;
  o.color = float4(c, 1.0);
  const float2 cur = i.cur_clip.xy / i.cur_clip.w;
  const float2 prev = i.prev_clip.xy / i.prev_clip.w;
  o.motion = (prev - cur) * float2(0.5, -0.5);
  return o;
}
