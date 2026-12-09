// Reference for kernels/k01_vec_add_i32.cl: c = a + b with two's-complement wrap, for gid < n.
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K01Args {
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline void ref_k01_vec_add_i32(const K01Args& a, std::span<const std::int32_t> in_a, std::span<const std::int32_t> in_b,
                                std::span<std::int32_t> c, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid < a.n) {
            const std::uint32_t sum = static_cast<std::uint32_t>(at(in_a, gid)) + static_cast<std::uint32_t>(at(in_b, gid));
            at(c, gid) = static_cast<std::int32_t>(sum);
        }
    });
}

}  // namespace vi::gpu_corpus
