// Fullscreen triangle from SV_VertexID: one oversized triangle (-1,1),(3,1),(-1,-3) that the rasterizer
// clips to the viewport. Avoids the diagonal seam/overdraw of a two-triangle quad.
struct VSOut {
  float4 pos : SV_Position;
};

VSOut main(uint vid : SV_VertexID) {
  const float2 uv = float2(float((vid << 1) & 2), float(vid & 2));
  VSOut o;
  o.pos = float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
  return o;
}
