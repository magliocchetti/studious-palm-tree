// Reference for kernels/k00_fill_u32.cl: out[gid] = value for gid < n; the rest is untouched.
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K00Args {
    std::uint32_t value = 0;
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline void ref_k00_fill_u32(const K00Args& a, std::span<std::uint32_t> out, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid < a.n)
            at(out, gid) = a.value;
    });
}

}  // namespace vi::gpu_corpus
