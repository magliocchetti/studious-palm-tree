/* k14_f16_convert: f32 -> f16 (round to nearest even), f16 -> f32 (exact), and one f16 multiply. */
kernel void k14_f16_convert(global const float* in, global half* out16, global float* back,
                            global half* sq16, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid >= n) {
        return;
    }
    const half h = vi_f32_to_f16(in[gid]);
    out16[gid] = h;
    back[gid] = vi_f16_to_f32(h);
    sq16[gid] = h * h;
}
