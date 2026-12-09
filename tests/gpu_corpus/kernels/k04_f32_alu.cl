/* k04_f32_alu: 8 f32 results per element, out[gid * 8 + k]. Inputs are never zero, NaN, Inf or
 * denormal (corpus_spec.json generators), so every operation has one IEEE-defined result. */
kernel void k04_f32_alu(global const float* a, global const float* b, global const float* c,
                        global float* out, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid >= n) {
        return;
    }
    const float x = a[gid];
    const float y = b[gid];
    const float z = c[gid];
    global float* o = out + gid * 8u;
    o[0] = vi_fmaf(vi_fabsf(x), vi_fabsf(y), z);
    o[1] = vi_fminf(x, y);
    o[2] = vi_fmaxf(x, y);
    o[3] = vi_floorf(x * 4.0f);
    o[4] = vi_fabsf(x);
    o[5] = vi_copysignf(z, x);
    o[6] = x * y;
    o[7] = x - y;
}
