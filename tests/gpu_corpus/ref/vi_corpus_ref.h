// vi_corpus_ref.h -- shared pieces of the gfx1030 corpus C++ references (header-only, C++23).
//
// The references describe what each kernel in tests/gpu_corpus/kernels computes, in the same
// operation order, with float for f32. They are the oracle for the B2 interpreter and backend
// (bit-exact for integer kernels, within the manifest's ulp_budget for float kernels).
//
// Launch model (manifest "conventions"): `grid` counts work-groups per dimension, `workgroup_size`
// is the work-group size; lanes of a wave are consecutive flattened local ids, 32 per wave (gfx1030
// wave32: every kernel descriptor has ENABLE_WAVEFRONT_SIZE32 and metadata .wavefront_size 32).
//
// Inputs (manifest "generators"): one splitmix64 stream per buffer argument, initial state
// (seed << 32) | arg_index, one draw per element. splitmix64 is Sebastiano Vigna's public-domain
// generator (https://prng.di.unimi.it/splitmix64.c).
#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace vi::gpu_corpus {

inline constexpr std::uint32_t kWaveSize = 32;
// Every corpus kernel's metadata has .max_flat_workgroup_size 256 (out/<k>.notes.txt, the clang-18
// OpenCL default without reqd_work_group_size): larger work-groups cannot be dispatched.
inline constexpr std::uint32_t kMaxFlatWorkgroupSize = 256;

struct Grid {
    std::array<std::uint32_t, 3> groups{1, 1, 1};  // manifest "grid": work-groups per dimension
    std::array<std::uint32_t, 3> local{1, 1, 1};   // manifest "workgroup_size"
};

struct Item {
    std::array<std::uint32_t, 3> group;
    std::array<std::uint32_t, 3> local;
};

// Every work-item of the dispatch, work-group by work-group (z, y, x), then local z, y, x.
template <class F>
void for_each_item(const Grid& g, F&& f)
{
    for (std::uint32_t gz = 0; gz < g.groups[2]; ++gz)
        for (std::uint32_t gy = 0; gy < g.groups[1]; ++gy)
            for (std::uint32_t gx = 0; gx < g.groups[0]; ++gx)
                for (std::uint32_t lz = 0; lz < g.local[2]; ++lz)
                    for (std::uint32_t ly = 0; ly < g.local[1]; ++ly)
                        for (std::uint32_t lx = 0; lx < g.local[0]; ++lx)
                            f(Item{{gx, gy, gz}, {lx, ly, lz}});
}

// Bounds-checked element access: an out-of-range index is a configuration bug in the caller.
template <class T>
T& at(std::span<T> s, std::uint64_t i)
{
    if (i >= s.size())
        throw std::out_of_range("gpu_corpus reference: index " + std::to_string(i) + " outside a buffer of " +
                                std::to_string(s.size()) + " elements");
    return s[static_cast<std::size_t>(i)];
}

// Wave-level kernels (k08, k10, k11) are defined for 1-D work-groups only.
inline void require_1d(const Grid& g, const char* kernel, std::uint32_t max_local, bool full_waves)
{
    const bool ok = g.local[1] == 1 && g.local[2] == 1 && g.groups[1] == 1 && g.groups[2] == 1 &&
                    g.local[0] >= 1 && g.local[0] <= max_local && (!full_waves || g.local[0] % kWaveSize == 0);
    if (!ok)
        throw std::invalid_argument(std::string(kernel) + ": unsupported launch (1-D, local size limits)");
}

// ---- splitmix64 --------------------------------------------------------------------------
class SplitMix64 {
public:
    explicit constexpr SplitMix64(std::uint64_t state) noexcept : state_(state) {}
    constexpr std::uint64_t next() noexcept
    {
        state_ += 0x9E3779B97F4A7C15ull;
        std::uint64_t z = state_;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

private:
    std::uint64_t state_;
};

constexpr std::uint64_t stream_state(std::uint32_t seed, std::uint32_t arg_index) noexcept
{
    return (std::uint64_t{seed} << 32) | arg_index;
}

// gen "u32" (also used for i32 buffers: the same 32 bits, reinterpreted)
template <class T>
    requires(sizeof(T) == 4 && std::is_integral_v<T>)
void gen_u32(std::span<T> dst, std::uint32_t seed, std::uint32_t arg_index)
{
    SplitMix64 rng(stream_state(seed, arg_index));
    for (T& e : dst)
        e = static_cast<T>(static_cast<std::uint32_t>(rng.next() >> 32));
}

// gen "u32_below": (z >> 32) % bound
inline void gen_u32_below(std::span<std::uint32_t> dst, std::uint32_t seed, std::uint32_t arg_index, std::uint32_t bound)
{
    if (bound == 0)
        throw std::invalid_argument("gen_u32_below: bound 0");
    SplitMix64 rng(stream_state(seed, arg_index));
    for (std::uint32_t& e : dst)
        e = static_cast<std::uint32_t>(rng.next() >> 32) % bound;
}

// gen "u64"
inline void gen_u64(std::span<std::uint64_t> dst, std::uint32_t seed, std::uint32_t arg_index)
{
    SplitMix64 rng(stream_state(seed, arg_index));
    for (std::uint64_t& e : dst)
        e = rng.next();
}

// gen "f32": +-(1.m) * 2^e with e in [emin, emax]; never zero, denormal, Inf or NaN.
inline void gen_f32(std::span<float> dst, std::uint32_t seed, std::uint32_t arg_index, int emin, int emax, bool is_signed)
{
    if (emin > emax || emin < -126 || emax > 127)
        throw std::invalid_argument("gen_f32: exponent range must lie inside the normal f32 range");
    const auto span = static_cast<std::uint64_t>(emax - emin + 1);
    SplitMix64 rng(stream_state(seed, arg_index));
    for (float& e : dst) {
        const std::uint64_t z = rng.next();
        const auto mant = static_cast<std::uint32_t>(z >> 41);  // 23 bits
        const int ex = emin + static_cast<int>(((z >> 8) & 0xFFFFu) % span);
        const std::uint32_t sign = is_signed ? static_cast<std::uint32_t>(z & 1u) : 0u;
        e = std::bit_cast<float>((sign << 31) | (static_cast<std::uint32_t>(127 + ex) << 23) | mant);
    }
}

// ---- IEEE binary16 <-> binary32 ----------------------------------------------------------
// f32 -> f16 with round-to-nearest-even (the OpenCL default rounding for (half) conversions and
// v_cvt_f16_f32 under the default MODE). Overflow gives Inf; NaN stays a quiet NaN.
constexpr std::uint16_t f32_to_f16_rne(float f) noexcept
{
    const std::uint32_t x = std::bit_cast<std::uint32_t>(f);
    const auto sign = static_cast<std::uint32_t>((x >> 16) & 0x8000u);
    const std::uint32_t exp = (x >> 23) & 0xFFu;
    const std::uint32_t mant = x & 0x7FFFFFu;
    if (exp == 0xFFu)
        return static_cast<std::uint16_t>(sign | 0x7C00u | (mant != 0 ? (0x200u | (mant >> 13)) : 0u));
    const int e = static_cast<int>(exp) - 127 + 15;  // biased f16 exponent if normal
    if (e >= 0x1F)
        return static_cast<std::uint16_t>(sign | 0x7C00u);
    if (e <= 0) {
        // f16 subnormal (or zero): count units of 2^-24. f32 denormals are far below that range.
        if (exp == 0)
            return static_cast<std::uint16_t>(sign);
        const std::uint32_t m24 = mant | 0x800000u;
        const auto shift = static_cast<std::uint32_t>(14 - e);  // 14..
        if (shift > 24)
            return static_cast<std::uint16_t>(sign);  // < 2^-25: rounds to zero
        std::uint32_t k = m24 >> shift;
        const std::uint32_t rem = m24 & ((1u << shift) - 1u);
        const std::uint32_t half = 1u << (shift - 1u);
        if (rem > half || (rem == half && (k & 1u) != 0u))
            ++k;  // may become 0x400, the smallest normal: still the right encoding
        return static_cast<std::uint16_t>(sign | k);
    }
    std::uint32_t k = (static_cast<std::uint32_t>(e) << 10) | (mant >> 13);
    const std::uint32_t rem = mant & 0x1FFFu;
    if (rem > 0x1000u || (rem == 0x1000u && (k & 1u) != 0u))
        ++k;  // a carry into the exponent is correct, up to 0x7C00 = Inf
    return static_cast<std::uint16_t>(sign | k);
}

inline float f16_to_f32(std::uint16_t h) noexcept
{
    const std::uint32_t sign = (std::uint32_t{h} & 0x8000u) << 16;
    const std::uint32_t exp = (h >> 10) & 0x1Fu;
    const std::uint32_t mant = h & 0x3FFu;
    if (exp == 0) {
        const float mag = std::ldexp(static_cast<float>(mant), -24);  // exact
        return sign != 0 ? -mag : mag;
    }
    if (exp == 0x1F)
        return std::bit_cast<float>(sign | 0x7F800000u | (mant << 13));
    return std::bit_cast<float>(sign | ((exp - 15u + 127u) << 23) | (mant << 13));
}

// ---- ulp distance (for the manifest's ulp_budget) ------------------------------------------
// Distance in representable steps between two finite values of the same format.
inline std::uint64_t ulp_distance(float a, float b) noexcept
{
    auto key = [](float v) -> std::int64_t {
        const auto i = static_cast<std::int64_t>(std::bit_cast<std::int32_t>(v));
        return i < 0 ? std::int64_t{std::numeric_limits<std::int32_t>::min()} - i : i;
    };
    const std::int64_t d = key(a) - key(b);
    return static_cast<std::uint64_t>(d < 0 ? -d : d);
}

inline std::uint64_t ulp_distance_f16(std::uint16_t a, std::uint16_t b) noexcept
{
    auto key = [](std::uint16_t v) -> std::int64_t {
        const std::int64_t mag = v & 0x7FFF;
        return (v & 0x8000) != 0 ? -mag : mag;
    };
    const std::int64_t d = key(a) - key(b);
    return static_cast<std::uint64_t>(d < 0 ? -d : d);
}

}  // namespace vi::gpu_corpus
