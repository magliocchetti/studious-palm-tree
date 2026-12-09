/* k11_bpermute: cross-lane reads inside a wave32 with ds_bpermute. out[gid * 3 + k].
 * The divergent case reads only from lanes that are active in the same branch. */
kernel void k11_bpermute(global const uint* in, global uint* out, uint lsx)
{
    const uint lid = vi_local_id_x();
    const uint gid = vi_group_id_x() * lsx + lid;
    const uint lane = lid & 31u;
    const uint v = in[gid];
    global uint* o = out + gid * 3u;
    o[0] = vi_bpermute_u32((lane * 7u + 3u) & 31u, v);
    o[1] = vi_bpermute_u32(31u - lane, v + lane);
    uint r = 0xFFFFFFFFu;
    if ((lane & 1u) == 0u) {
        r = vi_bpermute_u32((lane + 2u) & 31u, v ^ 0xA5A5A5A5u);
    }
    o[2] = r;
}
