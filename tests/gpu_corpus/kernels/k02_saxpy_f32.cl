/* k02_saxpy_f32: y = a * x + y in place, as a separate multiply and add (FP_CONTRACT OFF). */
kernel void k02_saxpy_f32(global const float* x, global float* y, float a, uint n, uint lsx)
{
    const uint gid = vi_global_id_x(lsx);
    if (gid < n) {
        const float p = a * x[gid];
        y[gid] = p + y[gid];
    }
}
