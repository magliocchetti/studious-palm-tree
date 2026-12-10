// Frame-id HUD: seven-segment digits inside a box (the pass is scissored to that box). Drawn after tonemapping,
// so the upscaled colour stays HUD-less (what a frame-generation present path tags).
struct DigitsConstants {
  uint value;       // number to print
  uint num_digits;  // decimal digits of value (>= 1)
  uint origin_x;    // box top-left, output pixels
  uint origin_y;
  uint cell_w;      // digit cell size
  uint cell_h;
  uint gap;         // spacing between cells and around the box
  uint pad0;
  float4 fg;
  float4 bg;
};
ConstantBuffer<DigitsConstants> g_dg : register(b0);

// Segment bits: a=1 (top) b=2 (upper right) c=4 (lower right) d=8 (bottom) e=16 (lower left) f=32 (upper left)
// g=64 (middle).
static const uint kSegments[10] = {0x3Fu, 0x06u, 0x5Bu, 0x4Fu, 0x66u, 0x6Du, 0x7Du, 0x07u, 0x7Fu, 0x6Fu};

float4 main(float4 pos : SV_Position) : SV_Target {
  const int gap = int(g_dg.gap);
  const int w = int(g_dg.cell_w);
  const int h = int(g_dg.cell_h);
  const int2 q = int2(pos.xy) - int2(int(g_dg.origin_x), int(g_dg.origin_y)) - int2(gap, gap);
  if (q.x < 0 || q.y < 0 || q.y >= h) return g_dg.bg;
  const int pitch = w + gap;
  const uint idx = uint(q.x / pitch);
  if (idx >= g_dg.num_digits) return g_dg.bg;
  const int lx = q.x - int(idx) * pitch;
  const int ly = q.y;
  if (lx >= w) return g_dg.bg;

  uint v = g_dg.value;
  for (uint k = idx + 1u; k < g_dg.num_digits; ++k) v /= 10u;
  const uint seg = kSegments[v % 10u];

  const int t = max(1, w / 5);
  const int mid = h / 2;
  bool on = false;
  if ((seg & 0x01u) != 0u && ly < t) on = true;
  if ((seg & 0x08u) != 0u && ly >= h - t) on = true;
  if ((seg & 0x40u) != 0u && ly >= mid - t / 2 && ly < mid - t / 2 + t) on = true;
  if ((seg & 0x20u) != 0u && lx < t && ly <= mid) on = true;
  if ((seg & 0x02u) != 0u && lx >= w - t && ly <= mid) on = true;
  if ((seg & 0x10u) != 0u && lx < t && ly >= mid) on = true;
  if ((seg & 0x04u) != 0u && lx >= w - t && ly >= mid) on = true;
  return on ? g_dg.fg : g_dg.bg;
}
