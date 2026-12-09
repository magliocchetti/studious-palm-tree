// Reference for kernels/k04_f32_alu.cl: 8 f32 results per element, out[gid * 8 + k].
// Inputs never hold zero, NaN, Inf or denormals, so fmin/fmax/copysign have one defined answer.
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K04Args {
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline constexpr std::uint32_t kK04Results = 8;

inline void ref_k04_f32_alu(const K04Args& a, std::span<const float> in_a, std::span<const float> in_b,
                            std::span<const float> in_c, std::span<float> out, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid >= a.n)
            return;
        const float x = at(in_a, gid);
        const float y = at(in_b, gid);
        const float z = at(in_c, gid);
        const std::uint64_t base = std::uint64_t{gid} * kK04Results;
        auto o = [&](std::uint32_t k) -> float& { return at(out, base + k); };
        o(0) = std::fma(std::fabs(x), std::fabs(y), z);  // one rounding, like v_fma_f32
        o(1) = std::fmin(x, y);
        o(2) = std::fmax(x, y);
        const float x4 = x * 4.0f;  // exact (power of two, no overflow in the input range)
        o(3) = std::floor(x4);
        o(4) = std::fabs(x);
        o(5) = std::copysign(z, x);
        o(6) = x * y;
        o(7) = x - y;
    });
}

}  // namespace vi::gpu_corpus
