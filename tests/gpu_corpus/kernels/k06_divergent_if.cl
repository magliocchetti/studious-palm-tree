/* k06_divergent_if: per-lane if / else-if / else. Two arms read a lookup buffer, so the compiler
 * keeps real branches (exec masking) instead of selects. */
kernel void k06_divergent_if(global const uint* in, global const uint* tbl, global uint* out, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid >= n) {
        return;
    }
    const uint v = in[gid];
    uint r;
    if ((v & 3u) == 0u) {
        r = tbl[(v >> 2) & 15u] + v;
    } else if ((v & 3u) == 1u) {
        r = (v ^ 0x5A5A5A5Au) * 3u;
    } else {
        r = tbl[16u + ((v >> 8) & 15u)] ^ (v >> 1);
        if ((r & 1u) != 0u) {
            r = r + 7u;
        }
    }
    out[gid] = r;
}
