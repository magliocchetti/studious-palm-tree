// Reference for kernels/k08_lds_reduce.cl: per-work-group sum through a 128-entry LDS array.
// Each step reads tmp[lid] and tmp[lid + s] and writes tmp[lid] only for lid < s, so no lane writes
// a slot another lane reads in the same step: running the lanes in order is the barrier semantics.
#pragma once
#include "vi_corpus_ref.h"

namespace vi::gpu_corpus {

struct K08Args {
    std::uint32_t n = 0;
    std::uint32_t lsx = 0;
};

inline constexpr std::uint32_t kK08LdsSlots = 128;  // `local uint tmp[128]` (512-byte group segment)

inline void ref_k08_lds_reduce(const K08Args& a, std::span<const std::uint32_t> in, std::span<std::uint32_t> out,
                               const Grid& g)
{
    require_1d(g, "k08_lds_reduce", kK08LdsSlots, false);
    for (std::uint32_t gx = 0; gx < g.groups[0]; ++gx) {
        std::array<std::uint32_t, kK08LdsSlots> tmp{};
        for (std::uint32_t lid = 0; lid < g.local[0]; ++lid) {
            const std::uint32_t gid = gx * a.lsx + lid;
            tmp[lid] = gid < a.n ? at(in, gid) : 0u;
        }
        for (std::uint32_t s = 64u; s > 0u; s >>= 1) {
            for (std::uint32_t lid = 0; lid < g.local[0]; ++lid) {
                if (lid < s && lid + s < a.lsx)
                    tmp[lid] = tmp[lid] + tmp[lid + s];
            }
        }
        at(out, gx) = tmp[0];
    }
}

}  // namespace vi::gpu_corpus
