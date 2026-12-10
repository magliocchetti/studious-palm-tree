// Native upscaler (IUpscaler "native"): bilinear resample of the scene colour from the internal extent to the
// output extent (a plain copy when both extents match).
struct UpscaleConstants {
  uint src_srv;
  uint dst_uav;
  uint src_width;
  uint src_height;
  uint dst_width;
  uint dst_height;
  uint pad0;
  uint pad1;
  uint4 pad2;
  uint4 pad3;
};
ConstantBuffer<UpscaleConstants> g_up : register(b0);
SamplerState g_linear : register(s0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_up.dst_width || id.y >= g_up.dst_height) return;
  Texture2D<float4> src = ResourceDescriptorHeap[g_up.src_srv];
  RWTexture2D<float4> dst = ResourceDescriptorHeap[g_up.dst_uav];
  float4 c;
  if (g_up.src_width == g_up.dst_width && g_up.src_height == g_up.dst_height) {
    c = src.Load(int3(int2(id.xy), 0));
  } else {
    const float2 uv = (float2(id.xy) + 0.5) / float2(g_up.dst_width, g_up.dst_height);
    c = src.SampleLevel(g_linear, uv, 0.0);
  }
  dst[id.xy] = c;
}
