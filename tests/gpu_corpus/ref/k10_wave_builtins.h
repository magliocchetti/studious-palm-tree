// Reference for kernels/k10_wave_builtins.cl, out[gid * 4 + k]:
//   0  readfirstlane(v) with every lane active      -> v of lane 0 of the wave
//   1  ballot(v & 1)    with every lane active      -> bit L set when lane L has v & 1
//   2  inside if (v & 4): ballot(v & 8)              -> only lanes inside the branch contribute;
//      lanes outside the branch store 0xFFFFFFFF
//   3  inside if (v & 2): readfirstlane(local id)    -> local id of the lowest lane inside the
//      branch; lanes outside store 0xFFFFFFFF
// Waves are 32 consecutive local ids; the launch must give full waves (manifest launch_constraints).
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K10Args {
    std::uint32_t lsx = 0;
};

inline constexpr std::uint32_t kK10Results = 4;

inline void ref_k10_wave_builtins(const K10Args& a, std::span<const std::uint32_t> in, std::span<std::uint32_t> out,
                                  const Grid& g)
{
    require_1d(g, "k10_wave_builtins", kMaxFlatWorkgroupSize, true);
    for (std::uint32_t gx = 0; gx < g.groups[0]; ++gx) {
        for (std::uint32_t wave = 0; wave < g.local[0] / kWaveSize; ++wave) {
            std::array<std::uint32_t, kWaveSize> v{};
            std::array<std::uint32_t, kWaveSize> gid{};
            for (std::uint32_t lane = 0; lane < kWaveSize; ++lane) {
                gid[lane] = gx * a.lsx + wave * kWaveSize + lane;
                v[lane] = at(in, gid[lane]);
            }
            std::uint32_t ballot_all = 0;
            std::uint32_t ballot_div = 0;
            std::uint32_t first_div = kWaveSize;
            for (std::uint32_t lane = 0; lane < kWaveSize; ++lane) {
                if ((v[lane] & 1u) != 0u)
                    ballot_all |= 1u << lane;
                if ((v[lane] & 4u) != 0u && (v[lane] & 8u) != 0u)
                    ballot_div |= 1u << lane;
                if ((v[lane] & 2u) != 0u && first_div == kWaveSize)
                    first_div = lane;
            }
            for (std::uint32_t lane = 0; lane < kWaveSize; ++lane) {
                const std::uint64_t base = std::uint64_t{gid[lane]} * kK10Results;
                at(out, base + 0) = v[0];
                at(out, base + 1) = ballot_all;
                at(out, base + 2) = (v[lane] & 4u) != 0u ? ballot_div : 0xFFFFFFFFu;
                at(out, base + 3) = (v[lane] & 2u) != 0u ? wave * kWaveSize + first_div : 0xFFFFFFFFu;
            }
        }
    }
}

}  // namespace vi::gpu_corpus
