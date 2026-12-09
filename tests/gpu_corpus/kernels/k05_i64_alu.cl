/* k05_i64_alu: 8 64-bit integer results per element, out[gid * 8 + k]. */
kernel void k05_i64_alu(global const ulong* a, global const ulong* b, global ulong* out, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid >= n) {
        return;
    }
    const ulong x = a[gid];
    const ulong y = b[gid];
    const ulong sh = y & 63ul;
    global ulong* o = out + gid * 8u;
    o[0] = x + y;
    o[1] = x - y;
    o[2] = x * y;
    o[3] = x ^ y;
    o[4] = x << sh;
    o[5] = x >> sh;
    o[6] = (ulong)((long)x >> sh);
    o[7] = (long)x < (long)y ? x : y;
}
