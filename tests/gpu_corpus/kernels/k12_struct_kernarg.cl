/* k12_struct_kernarg: a 16-byte struct passed by value in the kernarg segment. */
typedef struct {
    uint mul;
    uint add;
    int shift;
    float scale;
} vi_k12_params;

kernel void k12_struct_kernarg(global const uint* in, global uint* out, global float* outf,
                               vi_k12_params p, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid >= n) {
        return;
    }
    const uint v = in[gid];
    out[gid * 2u] = v * p.mul + p.add;
    out[gid * 2u + 1u] = (uint)((int)v >> ((uint)p.shift & 31u));
    outf[gid] = (float)(v & 0xFFFFu) * p.scale;
}
