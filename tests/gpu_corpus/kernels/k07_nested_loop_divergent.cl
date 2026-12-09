/* k07_nested_loop_divergent: data-dependent trip counts per lane (outer 1..8, inner 1..4). */
kernel void k07_nested_loop_divergent(global const uint* in, global uint* out, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid >= n) {
        return;
    }
    const uint v = in[gid];
    const uint outer = (v & 7u) + 1u;
    uint acc = v;
    for (uint i = 0u; i < outer; ++i) {
        const uint inner = ((v >> (3u + 2u * i)) & 3u) + 1u;
        for (uint j = 0u; j < inner; ++j) {
            acc = acc * 1664525u + 1013904223u + j;
            if ((acc & 0x100u) != 0u) {
                acc = acc ^ (i << 4);
            }
        }
    }
    out[gid] = acc;
}
