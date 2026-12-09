// Reference for kernels/k12_struct_kernarg.cl: a 16-byte struct passed by value in the kernarg
// segment (manifest arg "p": fields mul@0, add@4, shift@8, scale@12).
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K12Params {
    std::uint32_t mul = 0;
    std::uint32_t add = 0;
    std::int32_t shift = 0;
    float scale = 0.0f;
};
static_assert(sizeof(K12Params) == 16, "vi_k12_params is 16 bytes in the kernarg segment");

struct K12Args {
    K12Params p{};
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline void ref_k12_struct_kernarg(const K12Args& a, std::span<const std::uint32_t> in, std::span<std::uint32_t> out,
                                   std::span<float> outf, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid >= a.n)
            return;
        const std::uint32_t v = at(in, gid);
        at(out, std::uint64_t{gid} * 2u) = v * a.p.mul + a.p.add;
        at(out, std::uint64_t{gid} * 2u + 1u) =
            static_cast<std::uint32_t>(static_cast<std::int32_t>(v) >> (static_cast<std::uint32_t>(a.p.shift) & 31u));
        const float lo = static_cast<float>(v & 0xFFFFu);  // exact: < 2^24
        at(outf, gid) = lo * a.p.scale;
    });
}

}  // namespace vi::gpu_corpus
