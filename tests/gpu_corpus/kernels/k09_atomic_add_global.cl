/* k09_atomic_add_global: 16-bin weighted histogram with 32-bit global atomics. The final bins do
 * not depend on the order of the atomics. */
kernel void k09_atomic_add_global(global const uint* in, global uint* bins, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid < n) {
        const uint v = in[gid];
        (void)vi_atomic_add_u32(&bins[v & 15u], 1u + (v >> 28));
    }
}
