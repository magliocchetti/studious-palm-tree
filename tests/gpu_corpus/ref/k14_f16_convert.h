// Reference for kernels/k14_f16_convert.cl: h = f16(in) rounded to nearest even; back = f32(h);
// sq = f16(h * h). The f32 product of two f16 values is exact (11 + 11 significand bits <= 24), so
// rounding it once to f16 is the correctly rounded f16 multiply (v_mul_f16). f16 buffers hold the
// raw binary16 bits.
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K14Args {
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline void ref_k14_f16_convert(const K14Args& a, std::span<const float> in, std::span<std::uint16_t> out16,
                                std::span<float> back, std::span<std::uint16_t> sq16, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid >= a.n)
            return;
        const std::uint16_t h = f32_to_f16_rne(at(in, gid));
        at(out16, gid) = h;
        const float hf = f16_to_f32(h);
        at(back, gid) = hf;
        const float prod = hf * hf;  // exact
        at(sq16, gid) = f32_to_f16_rne(prod);
    });
}

}  // namespace vi::gpu_corpus
