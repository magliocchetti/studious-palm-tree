/* k08_lds_reduce: per-work-group sum of in[] through LDS with barriers. Works for any lsx in
 * 1..128 (1 to 4 waves of 32): a fixed 7-step tree that only adds partners below lsx. */
kernel void k08_lds_reduce(global const uint* in, global uint* out, uint n, uint lsx)
{
    local uint tmp[128];
    const uint lid = vi_local_id_x();
    const uint gid = vi_group_id_x() * lsx + lid;
    tmp[lid] = gid < n ? in[gid] : 0u;
    vi_barrier();
    for (uint s = 64u; s > 0u; s >>= 1) {
        if (lid < s && lid + s < lsx) {
            tmp[lid] = tmp[lid] + tmp[lid + s];
        }
        vi_barrier();
    }
    if (lid == 0u) {
        out[vi_group_id_x()] = tmp[0];
    }
}
