// Reference for kernels/k02_saxpy_f32.cl: y = a*x + y as ONE rounded multiply then ONE rounded add.
// The kernel is compiled with FP_CONTRACT OFF (probed by build_corpus.py); the two statements below
// keep MSVC from contracting them either (it contracts only under /fp:contract or /fp:fast).
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K02Args {
    float a = 0.0f;
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline void ref_k02_saxpy_f32(const K02Args& a, std::span<const float> x, std::span<float> y, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid < a.n) {
            const float p = a.a * at(x, gid);
            at(y, gid) = p + at(y, gid);
        }
    });
}

}  // namespace vi::gpu_corpus
