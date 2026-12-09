// Reference for kernels/k13_multi_dim.cl: 2-D transpose, out[x * height + y] = in[y * width + x]
// + (x << 16) + y, for x < width and y < height.
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K13Args {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t lsx = 0;
    std::uint32_t lsy = 0;
};

inline void ref_k13_multi_dim(const K13Args& a, std::span<const std::uint32_t> in, std::span<std::uint32_t> out, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t x = it.group[0] * a.lsx + it.local[0];
        const std::uint32_t y = it.group[1] * a.lsy + it.local[1];
        if (x < a.width && y < a.height)
            at(out, std::uint64_t{x} * a.height + y) = at(in, std::uint64_t{y} * a.width + x) + (x << 16) + y;
    });
}

}  // namespace vi::gpu_corpus
