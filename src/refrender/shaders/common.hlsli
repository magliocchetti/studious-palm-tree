// Shared declarations of the reference renderer (src/refrender). SM 6.6.
//
// One bindless root signature for every pass (built in renderer.cpp):
//   b0  16 x 32-bit root constants (a pass-specific struct of exactly 16 dwords)
//   b1  root CBV: FrameConstants (FrameRing, GPU upload heap)
//   t0  root SRV: StructuredBuffer<Instance> (FrameRing)
//   s0  static sampler, linear clamp;  s1 static sampler, point clamp
//   textures through ResourceDescriptorHeap[index] (CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED, binding tier 3).
// Matrices are row_major and multiply column vectors: clip = mul(M, float4(p, 1)).
#ifndef VI_REFRENDER_COMMON_HLSLI
#define VI_REFRENDER_COMMON_HLSLI

struct FrameConstants {
  row_major float4x4 view_proj;        // with sub-pixel jitter (when the upscaler asks for it)
  row_major float4x4 view_proj_nojit;
  row_major float4x4 prev_view_proj;   // previous frame, without jitter
  float4 camera_pos;                   // xyz
  float4 light_dir;                    // xyz: unit direction the light travels
  float4 params;                       // x = path t in [0,1), y = frame index, z/w = internal width/height
  float4 jitter;                       // xy = jitter in internal pixels
};
ConstantBuffer<FrameConstants> g_frame : register(b1);

// 64 bytes; mirrors vi::refrender::Instance (sim.h).
struct Instance {
  float3 pos;
  float scale;
  float3 prev_pos;
  float spin;
  float3 axis;
  float prev_spin;
  float3 color;
  uint token;
};

struct SceneConstants {
  uint shading_iterations;
  uint salt_probe;  // always 0xFFFFFFFF at run time (see scene_ps.hlsl)
  uint object_count;
  uint pad0;
  uint4 pad1;
  uint4 pad2;
  uint4 pad3;
};

struct SceneVaryings {
  float4 pos : SV_Position;
  float3 world : WORLDPOS;
  float3 normal : NORMAL;
  float3 color : COLOR;
  float4 cur_clip : CURCLIP;    // unjittered, this frame
  float4 prev_clip : PREVCLIP;  // unjittered, previous frame
};

// 32-bit integer finaliser; bit-exact twin of hash32() in sim.cpp.
uint vi_hash(uint x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

float vi_unit(uint h) { return float(h >> 8) * (1.0 / 16777216.0); }

// Rodrigues rotation of v about a unit axis.
float3 vi_rotate(float3 v, float3 axis, float angle) {
  float s, c;
  sincos(angle, s, c);
  return v * c + cross(axis, v) * s + axis * (dot(axis, v) * (1.0 - c));
}

#endif  // VI_REFRENDER_COMMON_HLSLI
