// Reference for kernels/k06_divergent_if.cl: per-lane if / else-if / else.
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K06Args {
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline void ref_k06_divergent_if(const K06Args& a, std::span<const std::uint32_t> in, std::span<const std::uint32_t> tbl,
                                 std::span<std::uint32_t> out, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid >= a.n)
            return;
        const std::uint32_t v = at(in, gid);
        std::uint32_t r = 0;
        if ((v & 3u) == 0u) {
            r = at(tbl, (v >> 2) & 15u) + v;
        } else if ((v & 3u) == 1u) {
            r = (v ^ 0x5A5A5A5Au) * 3u;
        } else {
            r = at(tbl, 16u + ((v >> 8) & 15u)) ^ (v >> 1);
            if ((r & 1u) != 0u)
                r = r + 7u;
        }
        at(out, gid) = r;
    });
}

}  // namespace vi::gpu_corpus
