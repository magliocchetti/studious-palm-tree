/* k13_multi_dim: 2-D grid; transposes a width x height matrix and tags each element with its
 * coordinates. Partial edge work-groups are masked by the bounds check. */
kernel void k13_multi_dim(global const uint* in, global uint* out, uint width, uint height, uint lsx, uint lsy)
{
    const uint x = vi_global_id_x(lsx);
    const uint y = vi_global_id_y(lsy);
    if (x < width && y < height) {
        out[x * height + y] = in[y * width + x] + (x << 16) + y;
    }
}
