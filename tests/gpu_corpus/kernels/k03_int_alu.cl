/* k03_int_alu: 16 integer results per element, out[gid * 16 + k].
 * Shift counts are masked explicitly; min/max are ternaries (OpenCL min/max are library calls);
 * mul_hi is the high half of a widened product (OpenCL mul_hi is a library call). */
kernel void k03_int_alu(global const uint* a, global const uint* b, global uint* out, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid >= n) {
        return;
    }
    const uint x = a[gid];
    const uint y = b[gid];
    const int xs = (int)x;
    const int ys = (int)y;
    const uint sh = y & 31u;
    global uint* o = out + gid * 16u;
    o[0] = x + y;
    o[1] = x - y;
    o[2] = x * y;
    o[3] = (uint)(((ulong)x * (ulong)y) >> 32);
    o[4] = (uint)(((long)xs * (long)ys) >> 32);
    o[5] = x << sh;
    o[6] = x >> sh;
    o[7] = (uint)(xs >> sh);
    o[8] = x & y;
    o[9] = x | y;
    o[10] = x ^ y;
    o[11] = x < y ? x : y;
    o[12] = x > y ? x : y;
    o[13] = (uint)(xs < ys ? xs : ys);
    o[14] = (uint)(xs > ys ? xs : ys);
    /* bitfield extract via shifts: offset 0..15, width 1..16 */
    const uint off = y & 15u;
    const uint width = ((y >> 4) & 15u) + 1u;
    o[15] = (x >> off) & ((1u << width) - 1u);
}
