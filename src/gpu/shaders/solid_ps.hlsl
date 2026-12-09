// Solid colour pixel shader; colour comes from the graphics root constants (b0, 8 dwords).
struct Params {
  float4 color;
  uint4 unused;
};
ConstantBuffer<Params> g : register(b0);

float4 main(float4 pos : SV_Position) : SV_Target0 {
  return g.color;
}
