// Reference for kernels/k11_bpermute.cl, out[gid * 3 + k] (lane = local id % 32):
//   0  value v of lane (lane * 7 + 3) % 32                      (a permutation: 7 is odd)
//   1  value (v + lane) of lane 31 - lane                       (lane reversal)
//   2  even lanes only: (v ^ 0xA5A5A5A5) of lane (lane + 2) % 32, an even, active lane;
//      odd lanes store 0xFFFFFFFF
// Waves are 32 consecutive local ids; the launch must give full waves (manifest launch_constraints).
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K11Args {
    std::uint32_t lsx = 0;
};

inline constexpr std::uint32_t kK11Results = 3;

inline void ref_k11_bpermute(const K11Args& a, std::span<const std::uint32_t> in, std::span<std::uint32_t> out, const Grid& g)
{
    require_1d(g, "k11_bpermute", kMaxFlatWorkgroupSize, true);
    for (std::uint32_t gx = 0; gx < g.groups[0]; ++gx) {
        for (std::uint32_t wave = 0; wave < g.local[0] / kWaveSize; ++wave) {
            std::array<std::uint32_t, kWaveSize> v{};
            std::array<std::uint32_t, kWaveSize> gid{};
            for (std::uint32_t lane = 0; lane < kWaveSize; ++lane) {
                gid[lane] = gx * a.lsx + wave * kWaveSize + lane;
                v[lane] = at(in, gid[lane]);
            }
            for (std::uint32_t lane = 0; lane < kWaveSize; ++lane) {
                const std::uint64_t base = std::uint64_t{gid[lane]} * kK11Results;
                at(out, base + 0) = v[(lane * 7u + 3u) & 31u];
                const std::uint32_t src = 31u - lane;
                at(out, base + 1) = v[src] + src;
                at(out, base + 2) = (lane & 1u) == 0u ? (v[(lane + 2u) & 31u] ^ 0xA5A5A5A5u) : 0xFFFFFFFFu;
            }
        }
    }
}

}  // namespace vi::gpu_corpus
