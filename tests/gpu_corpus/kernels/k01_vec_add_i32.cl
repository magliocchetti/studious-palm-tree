/* k01_vec_add_i32: c = a + b with two's-complement wrap (computed in uint: signed overflow is UB). */
kernel void k01_vec_add_i32(global const int* a, global const int* b, global int* c, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid < n) {
        c[gid] = (int)((uint)a[gid] + (uint)b[gid]);
    }
}
