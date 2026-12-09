// Basic triangle from SV_VertexID (no vertex buffer). Clip-space vertices:
//   (-0.5,-0.5) -> (0.0,0.5) -> (0.5,-0.5)   (clockwise = front-facing with D3D defaults)
// It covers the render-target centre and none of the corners, which the offscreen test relies on.
struct VSOut {
  float4 pos : SV_Position;
};

VSOut main(uint vid : SV_VertexID) {
  const float2 verts[3] = { float2(-0.5f, -0.5f), float2(0.0f, 0.5f), float2(0.5f, -0.5f) };
  VSOut o;
  o.pos = float4(verts[vid % 3], 0.0f, 1.0f);
  return o;
}
