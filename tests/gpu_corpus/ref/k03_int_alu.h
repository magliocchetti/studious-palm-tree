// Reference for kernels/k03_int_alu.cl: 16 integer results per element, out[gid * 16 + k].
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K03Args {
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline constexpr std::uint32_t kK03Results = 16;

inline void ref_k03_int_alu(const K03Args& a, std::span<const std::uint32_t> in_a, std::span<const std::uint32_t> in_b,
                            std::span<std::uint32_t> out, const Grid& g)
{
    for_each_item(g, [&](const Item& it) {
        const std::uint32_t gid = it.group[0] * a.lsx + it.local[0];
        if (gid >= a.n)
            return;
        const std::uint32_t x = at(in_a, gid);
        const std::uint32_t y = at(in_b, gid);
        const auto xs = static_cast<std::int32_t>(x);
        const auto ys = static_cast<std::int32_t>(y);
        const std::uint32_t sh = y & 31u;
        const std::uint64_t base = std::uint64_t{gid} * kK03Results;
        auto o = [&](std::uint32_t k) -> std::uint32_t& { return at(out, base + k); };
        o(0) = x + y;
        o(1) = x - y;
        o(2) = x * y;
        o(3) = static_cast<std::uint32_t>((std::uint64_t{x} * std::uint64_t{y}) >> 32);
        o(4) = static_cast<std::uint32_t>((std::int64_t{xs} * std::int64_t{ys}) >> 32);  // arithmetic shift (C++20)
        o(5) = x << sh;
        o(6) = x >> sh;
        o(7) = static_cast<std::uint32_t>(xs >> sh);
        o(8) = x & y;
        o(9) = x | y;
        o(10) = x ^ y;
        o(11) = x < y ? x : y;
        o(12) = x > y ? x : y;
        o(13) = static_cast<std::uint32_t>(xs < ys ? xs : ys);
        o(14) = static_cast<std::uint32_t>(xs > ys ? xs : ys);
        const std::uint32_t off = y & 15u;
        const std::uint32_t width = ((y >> 4) & 15u) + 1u;
        o(15) = (x >> off) & ((1u << width) - 1u);
    });
}

}  // namespace vi::gpu_corpus
