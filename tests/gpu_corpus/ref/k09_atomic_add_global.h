// Reference for kernels/k09_atomic_add_global.cl: bins[v & 15] += 1 + (v >> 28) for gid < n.
// The final bins are independent of atomic order (wrapping 32-bit adds commute).
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K09Args {
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline void ref_k09_atomic_add_global(const K09Args& a, std::span<const std::uint32_t> in, std::span<std::uint32_t> bins,
                                      const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid < a.n) {
            const std::uint32_t v = at(in, gid);
            at(bins, v & 15u) += 1u + (v >> 28);
        }
    });
}

}  // namespace vi::gpu_corpus
