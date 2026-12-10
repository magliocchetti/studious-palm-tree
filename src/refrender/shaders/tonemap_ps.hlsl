// Composites the upscaled scene colour and the particle density, Reinhard tonemap, into the RGBA8 output.
// Pixels with no geometry (alpha 0) and no particles are written as the exact background colour, so the output
// corners always equal it (headless determinism test).
struct TonemapConstants {
  uint color_srv;    // upscaled colour, output extent
  uint density_srv;  // R32_UINT particle density, internal extent
  uint out_width;
  uint out_height;
  uint in_width;
  uint in_height;
  uint pad0;
  uint pad1;
  float4 background;  // rgb
  float4 glow;        // rgb: particle colour
};
ConstantBuffer<TonemapConstants> g_tm : register(b0);

float4 main(float4 pos : SV_Position) : SV_Target {
  Texture2D<float4> color = ResourceDescriptorHeap[g_tm.color_srv];
  Texture2D<uint> density = ResourceDescriptorHeap[g_tm.density_srv];
  const int2 p = int2(pos.xy);
  const float4 c = color.Load(int3(p, 0));
  const float2 scale = float2(g_tm.in_width, g_tm.in_height) / float2(g_tm.out_width, g_tm.out_height);
  const int2 ip = min(int2(float2(p) * scale), int2(int(g_tm.in_width) - 1, int(g_tm.in_height) - 1));
  const uint d = density.Load(int3(ip, 0));
  if (c.a <= 0.0 && d == 0u) return float4(g_tm.background.rgb, 1.0);
  const float glow = 1.0 - exp(-0.12 * float(d));
  const float3 hdr = c.rgb + glow * g_tm.glow.rgb;
  const float3 ldr = hdr / (1.0 + hdr);
  const float a = saturate(c.a + glow);
  return float4(lerp(g_tm.background.rgb, ldr, a), 1.0);
}
