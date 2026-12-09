/* k00_fill_u32: out[gid] = value for gid < n. Elements at and beyond n stay untouched. */
kernel void k00_fill_u32(global uint* out, uint value, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid < n) {
        out[gid] = value;
    }
}
