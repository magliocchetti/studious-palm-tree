// Procedural instanced cubes: 36 vertices per instance from SV_VertexID, transform from the instance buffer.
#include "common.hlsli"

StructuredBuffer<Instance> g_instances : register(t0);

static const float3 kFaceNormal[6] = {float3(1, 0, 0),  float3(-1, 0, 0), float3(0, 1, 0),
                                      float3(0, -1, 0), float3(0, 0, 1),  float3(0, 0, -1)};
static const float3 kFaceU[6] = {float3(0, 1, 0), float3(0, 1, 0), float3(0, 0, 1),
                                 float3(0, 0, 1), float3(1, 0, 0), float3(1, 0, 0)};
// Two triangles per face: quad corners (0,1,2) and (0,2,3).
static const uint kQuadCorner[6] = {0, 1, 2, 0, 2, 3};

SceneVaryings main(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
  const uint face = vid / 6;
  const uint corner = kQuadCorner[vid % 6];
  const float3 n = kFaceNormal[face];
  const float3 u = kFaceU[face];
  const float3 v = cross(n, u);
  const float su = (corner == 1 || corner == 2) ? 1.0 : -1.0;
  const float sv = (corner >= 2) ? 1.0 : -1.0;
  const float3 local = n + su * u + sv * v;  // a corner of the [-1,1]^3 cube

  const Instance inst = g_instances[iid];
  const float3 world = inst.pos + vi_rotate(local * inst.scale, inst.axis, inst.spin);
  const float3 prev = inst.prev_pos + vi_rotate(local * inst.scale, inst.axis, inst.prev_spin);

  SceneVaryings o;
  o.pos = mul(g_frame.view_proj, float4(world, 1.0));
  o.world = world;
  o.normal = vi_rotate(n, inst.axis, inst.spin);
  o.color = inst.color;
  o.cur_clip = mul(g_frame.view_proj_nojit, float4(world, 1.0));
  o.prev_clip = mul(g_frame.prev_view_proj, float4(prev, 1.0));
  return o;
}
