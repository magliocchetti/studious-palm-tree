// Reference for kernels/k07_nested_loop_divergent.cl: per-lane trip counts (outer 1..8, inner 1..4).
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K07Args {
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline void ref_k07_nested_loop_divergent(const K07Args& a, std::span<const std::uint32_t> in, std::span<std::uint32_t> out,
                                          const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid >= a.n)
            return;
        const std::uint32_t v = at(in, gid);
        const std::uint32_t outer = (v & 7u) + 1u;
        std::uint32_t acc = v;
        for (std::uint32_t i = 0; i < outer; ++i) {
            const std::uint32_t inner = ((v >> (3u + 2u * i)) & 3u) + 1u;
            for (std::uint32_t j = 0; j < inner; ++j) {
                acc = acc * 1664525u + 1013904223u + j;
                if ((acc & 0x100u) != 0u)
                    acc = acc ^ (i << 4);
            }
        }
        at(out, gid) = acc;
    });
}

}  // namespace vi::gpu_corpus
