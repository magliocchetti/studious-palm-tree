// Reference for kernels/k05_i64_alu.cl: 8 64-bit integer results per element, out[gid * 8 + k].
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K05Args {
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline constexpr std::uint32_t kK05Results = 8;

inline void ref_k05_i64_alu(const K05Args& a, std::span<const std::uint64_t> in_a, std::span<const std::uint64_t> in_b,
                            std::span<std::uint64_t> out, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid >= a.n)
            return;
        const std::uint64_t x = at(in_a, gid);
        const std::uint64_t y = at(in_b, gid);
        const std::uint64_t sh = y & 63u;
        const std::uint64_t base = std::uint64_t{gid} * kK05Results;
        auto o = [&](std::uint32_t k) -> std::uint64_t& { return at(out, base + k); };
        o(0) = x + y;
        o(1) = x - y;
        o(2) = x * y;
        o(3) = x ^ y;
        o(4) = x << sh;
        o(5) = x >> sh;
        o(6) = static_cast<std::uint64_t>(static_cast<std::int64_t>(x) >> sh);  // arithmetic shift (C++20)
        o(7) = static_cast<std::int64_t>(x) < static_cast<std::int64_t>(y) ? x : y;
    });
}

}  // namespace vi::gpu_corpus
