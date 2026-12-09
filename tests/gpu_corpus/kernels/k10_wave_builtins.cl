/* k10_wave_builtins: readfirstlane and ballot, uniform and under divergent exec. out[gid * 4 + k].
 * The grid must cover in[] exactly (no bounds check), so every wave starts fully active. */
kernel void k10_wave_builtins(global const uint* in, global uint* out, uint lsx)
{
    const uint lid = vi_local_id_x();
    const uint gid = vi_group_id_x() * lsx + lid;
    const uint v = in[gid];
    global uint* o = out + gid * 4u;
    o[0] = vi_readfirstlane_u32(v);
    o[1] = vi_ballot((v & 1u) != 0u);
    uint r2 = 0xFFFFFFFFu;
    if ((v & 4u) != 0u) {
        r2 = vi_ballot((v & 8u) != 0u);
    }
    o[2] = r2;
    uint r3 = 0xFFFFFFFFu;
    if ((v & 2u) != 0u) {
        r3 = vi_readfirstlane_u32(lid);
    }
    o[3] = r3;
}
