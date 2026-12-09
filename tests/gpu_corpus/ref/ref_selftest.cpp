// ref_selftest.cpp -- self-test of the gfx1030 corpus C++ references (standalone, no project libs).
//
// Checks the shared helpers against known answers (splitmix64 goldens, IEEE binary16 rounding
// including every f16 midpoint), then runs every reference on its corpus_spec.json default launch
// for seeds 1, 2, 3 and checks properties computed a second, independent way (direct sums, bin
// counts, permutations, inverse transforms, untouched tails). Exit code 0 = pass.
//
// Not registered with ctest by b2_corpus (it owns no build files); see the wave-0 integration notes.
#include "k00_fill_u32.h"
#include "k01_vec_add_i32.h"
#include "k02_saxpy_f32.h"
#include "k03_int_alu.h"
#include "k04_f32_alu.h"
#include "k05_i64_alu.h"
#include "k06_divergent_if.h"
#include "k07_nested_loop_divergent.h"
#include "k08_lds_reduce.h"
#include "k09_atomic_add_global.h"
#include "k10_wave_builtins.h"
#include "k11_bpermute.h"
#include "k12_struct_kernarg.h"
#include "k13_multi_dim.h"
#include "k14_f16_convert.h"

#include <algorithm>
#include <cstdio>
#include <vector>

namespace {

using namespace vi::gpu_corpus;

int g_failures = 0;

void check(bool ok, const char* what, long long detail = 0)
{
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s (%lld)\n", what, detail);
    }
}

Grid grid1d(std::uint32_t groups, std::uint32_t local)
{
    return Grid{{groups, 1, 1}, {local, 1, 1}};
}

std::vector<std::uint32_t> u32s(std::size_t n, std::uint32_t seed, std::uint32_t arg)
{
    std::vector<std::uint32_t> v(n);
    gen_u32(std::span<std::uint32_t>(v), seed, arg);
    return v;
}

void test_helpers()
{
    SplitMix64 r0(0);
    check(r0.next() == 0xE220A8397B1DCDAFull, "splitmix64 seed 0 #1");
    check(r0.next() == 0x6E789E6AA1B965F4ull, "splitmix64 seed 0 #2");
    check(r0.next() == 0x06C45D188009454Full, "splitmix64 seed 0 #3");

    const auto u = u32s(4, 1, 0);
    check(u[0] == 0xC42C5A1Au && u[1] == 0x37AD5FDDu && u[2] == 0xAF579789u && u[3] == 0x7297D929u, "gen_u32 seed 1 arg 0");
    std::vector<std::uint32_t> b(4);
    gen_u32_below(std::span<std::uint32_t>(b), 3, 2, 16);
    check(b[0] == 6 && b[1] == 7 && b[2] == 8 && b[3] == 15, "gen_u32_below seed 3 arg 2");
    std::vector<std::uint64_t> w(2);
    gen_u64(std::span<std::uint64_t>(w), 2, 5);
    check(w[0] == 0xC75DBBC736C00A84ull && w[1] == 0x26902B73D69C1E6Aull, "gen_u64 seed 2 arg 5");
    std::vector<float> f(3);
    gen_f32(std::span<float>(f), 2, 1, -1, 1, true);
    check(std::bit_cast<std::uint32_t>(f[0]) == 0xBFE242C1u && std::bit_cast<std::uint32_t>(f[1]) == 0xC061369Fu &&
              std::bit_cast<std::uint32_t>(f[2]) == 0xBF31AA74u,
          "gen_f32 seed 2 arg 1 [-1,1] signed");
    gen_f32(std::span<float>(f), 1, 0, 0, 1, false);
    check(std::bit_cast<std::uint32_t>(f[0]) == 0x4062162Du && std::bit_cast<std::uint32_t>(f[1]) == 0x401BD6AFu &&
              std::bit_cast<std::uint32_t>(f[2]) == 0x3FD7ABCBu,
          "gen_f32 seed 1 arg 0 [0,1] unsigned");
    std::vector<float> big(4096);
    gen_f32(std::span<float>(big), 7, 3, -6, 6, true);
    bool in_range = true;
    for (float x : big)
        in_range = in_range && std::fabs(x) >= 0.015625f && std::fabs(x) < 128.0f;
    check(in_range, "gen_f32 range [-6,6] stays in [2^-6, 2^7)");

    // binary16 known answers (cross-checked with Python struct 'e', IEEE round-half-even)
    struct Kat { float f; std::uint16_t h; };
    const Kat kats[] = {{1.0f, 0x3C00}, {65504.0f, 0x7BFF}, {65519.0f, 0x7BFF}, {65520.0f, 0x7C00},
                        {std::ldexp(1.0f, -24), 0x0001}, {std::ldexp(1.0f, -25), 0x0000},
                        {std::ldexp(1.5f, -25), 0x0001}, {0.1f, 0x2E66}, {-2.0f, 0xC000},
                        {1.0f / 3.0f, 0x3555}, {std::ldexp(1.0f, -14), 0x0400}, {-0.0f, 0x8000},
                        {std::numeric_limits<float>::infinity(), 0x7C00}};
    for (const Kat& k : kats)
        check(f32_to_f16_rne(k.f) == k.h, "f32_to_f16_rne known answer", k.h);

    // every finite f16 round-trips, and every midpoint between neighbours rounds to the even one
    int bad_round = 0;
    for (std::uint32_t h = 0; h < 0x7C00u; ++h) {
        const float x = f16_to_f32(static_cast<std::uint16_t>(h));
        if (f32_to_f16_rne(x) != h || f32_to_f16_rne(-x) != (h | 0x8000u))
            ++bad_round;
        // above the largest finite f16 (0x7BFF = 65504) the next step would be 65536 (0x7C00 = Inf)
        const float next = h == 0x7BFFu ? 65536.0f : f16_to_f32(static_cast<std::uint16_t>(h + 1));
        const float mid = x + (next - x) * 0.5f;  // exact: needs 12 significant bits
        const std::uint32_t even = (h & 1u) == 0u ? h : h + 1;
        if (f32_to_f16_rne(mid) != even || f32_to_f16_rne(std::nextafter(mid, 0.0f)) != h ||
            f32_to_f16_rne(std::nextafter(mid, 1e30f)) != h + 1)
            ++bad_round;
    }
    check(bad_round == 0, "f16 round trip / midpoint ties-to-even", bad_round);

    check(ulp_distance(1.0f, std::nextafter(1.0f, 2.0f)) == 1, "ulp_distance 1 step");
    check(ulp_distance(-0.0f, 0.0f) == 0, "ulp_distance signed zeros");
    check(ulp_distance(-std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::denorm_min()) == 2,
          "ulp_distance across zero");
    check(ulp_distance_f16(0x3C00, 0x3C01) == 1 && ulp_distance_f16(0x8001, 0x0001) == 2, "ulp_distance_f16");
}

void test_known_vectors()
{
    // k03: x = 0x80000000, y = 0xFFFFFFFF (expected values computed by hand)
    const std::uint32_t a3[] = {0x80000000u};
    const std::uint32_t b3[] = {0xFFFFFFFFu};
    std::vector<std::uint32_t> o3(16);
    ref_k03_int_alu(K03Args{1, 1}, a3, b3, std::span<std::uint32_t>(o3), grid1d(1, 1));
    const std::uint32_t e3[16] = {0x7FFFFFFFu, 0x80000001u, 0x80000000u, 0x7FFFFFFFu, 0x00000000u, 0x00000000u,
                                  0x00000001u, 0xFFFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u,
                                  0xFFFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0x00000000u};
    for (int k = 0; k < 16; ++k)
        check(o3[static_cast<std::size_t>(k)] == e3[k], "k03 known vector slot", k);

    // k05: x = ~0, y = 2
    const std::uint64_t a5[] = {~0ull};
    const std::uint64_t b5[] = {2ull};
    std::vector<std::uint64_t> o5(8);
    ref_k05_i64_alu(K05Args{1, 1}, a5, b5, std::span<std::uint64_t>(o5), grid1d(1, 1));
    const std::uint64_t e5[8] = {1ull, 0xFFFFFFFFFFFFFFFDull, 0xFFFFFFFFFFFFFFFEull, 0xFFFFFFFFFFFFFFFDull,
                                 0xFFFFFFFFFFFFFFFCull, 0x3FFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, ~0ull};
    for (int k = 0; k < 8; ++k)
        check(o5[static_cast<std::size_t>(k)] == e5[k], "k05 known vector slot", k);

    // k14: 0.1f -> 0x2E66; sq = f16(0.0999755859375^2)
    const float i14[] = {0.1f};
    std::vector<std::uint16_t> h14(1), s14(1);
    std::vector<float> b14(1);
    ref_k14_f16_convert(K14Args{1, 1}, i14, std::span<std::uint16_t>(h14), std::span<float>(b14),
                        std::span<std::uint16_t>(s14), grid1d(1, 1));
    check(h14[0] == 0x2E66 && b14[0] == 0.0999755859375f, "k14 0.1 conversion");
    check(s14[0] == f32_to_f16_rne(0.0999755859375f * 0.0999755859375f), "k14 0.1 square");
}

void test_kernels(std::uint32_t seed)
{
    {  // k00: wg 64, grid 5, out 320, n 300
        auto out = u32s(320, seed, 0);
        const auto before = out;
        ref_k00_fill_u32(K00Args{3237998097u, 300, 64}, std::span<std::uint32_t>(out), grid1d(5, 64));
        bool ok = true;
        for (std::size_t i = 0; i < out.size(); ++i)
            ok = ok && out[i] == (i < 300 ? 3237998097u : before[i]);
        check(ok, "k00 fill + untouched tail", seed);
    }
    {  // k01: wg 64, grid 16, n 1000, c 1024
        std::vector<std::int32_t> a(1000), b(1000), c(1024);
        gen_u32(std::span<std::int32_t>(a), seed, 0);
        gen_u32(std::span<std::int32_t>(b), seed, 1);
        gen_u32(std::span<std::int32_t>(c), seed, 2);
        const auto before = c;
        ref_k01_vec_add_i32(K01Args{1000, 64}, a, b, std::span<std::int32_t>(c), grid1d(16, 64));
        bool ok = true;
        for (std::size_t i = 0; i < c.size(); ++i)
            ok = ok && (i < 1000 ? static_cast<std::uint32_t>(c[i]) ==
                                       static_cast<std::uint32_t>(a[i]) + static_cast<std::uint32_t>(b[i])
                                 : c[i] == before[i]);
        check(ok, "k01 wrap add + untouched tail", seed);
    }
    {  // k02: wg 64, grid 8, n 500
        std::vector<float> x(500), y(512);
        gen_f32(std::span<float>(x), seed, 0, 0, 1, false);
        gen_f32(std::span<float>(y), seed, 1, 0, 1, false);
        const auto before = y;
        ref_k02_saxpy_f32(K02Args{1.5f, 500, 64}, x, std::span<float>(y), grid1d(8, 64));
        bool ok = true;
        for (std::size_t i = 0; i < y.size(); ++i) {
            if (i >= 500) {
                ok = ok && std::bit_cast<std::uint32_t>(y[i]) == std::bit_cast<std::uint32_t>(before[i]);
                continue;
            }
            const double exact = 1.5 * static_cast<double>(x[i]) + static_cast<double>(before[i]);
            ok = ok && ulp_distance(y[i], static_cast<float>(exact)) <= 1;  // two roundings vs one
        }
        check(ok, "k02 saxpy within 1 ulp of the exact value", seed);
    }
    {  // k03 / k05 / k06 / k07: run the default launch (bounds-checked spans catch any overrun)
        auto a = u32s(250, seed, 0), b = u32s(250, seed, 1);
        std::vector<std::uint32_t> out(4000);
        ref_k03_int_alu(K03Args{250, 64}, a, b, std::span<std::uint32_t>(out), grid1d(4, 64));
        bool ok = true;
        for (std::size_t i = 0; i < 250; ++i)
            ok = ok && out[i * 16 + 0] - b[i] == a[i] && (out[i * 16 + 8] | out[i * 16 + 10]) == out[i * 16 + 9];
        check(ok, "k03 add/and/or/xor identities", seed);

        std::vector<std::uint64_t> a5(256), b5(256), o5(2048);
        gen_u64(std::span<std::uint64_t>(a5), seed, 0);
        gen_u64(std::span<std::uint64_t>(b5), seed, 1);
        ref_k05_i64_alu(K05Args{256, 64}, a5, b5, std::span<std::uint64_t>(o5), grid1d(4, 64));
        ok = true;
        for (std::size_t i = 0; i < 256; ++i)
            ok = ok && o5[i * 8 + 1] + b5[i] == a5[i] && (o5[i * 8 + 7] == a5[i] || o5[i * 8 + 7] == b5[i]);
        check(ok, "k05 sub/select identities", seed);

        auto in6 = u32s(500, seed, 0), tbl = u32s(32, seed, 1), out6 = u32s(512, seed, 2);
        const auto before6 = out6;
        ref_k06_divergent_if(K06Args{500, 64}, in6, tbl, std::span<std::uint32_t>(out6), grid1d(8, 64));
        ok = std::equal(out6.begin() + 500, out6.end(), before6.begin() + 500);
        for (std::size_t i = 0; i < 500; ++i)
            if ((in6[i] & 3u) == 1u)
                ok = ok && out6[i] == (in6[i] ^ 0x5A5A5A5Au) * 3u;
        check(ok, "k06 middle arm + untouched tail", seed);

        auto in7 = u32s(256, seed, 0);
        std::vector<std::uint32_t> out7(256);
        ref_k07_nested_loop_divergent(K07Args{256, 64}, in7, std::span<std::uint32_t>(out7), grid1d(4, 64));
        std::uint32_t acc = in7[0];  // lane 0 recomputed with an explicit trip count table
        for (std::uint32_t i = 0; i <= (in7[0] & 7u); ++i)
            for (std::uint32_t j = 0; j <= ((in7[0] >> (3u + 2u * i)) & 3u); ++j) {
                acc = acc * 1664525u + 1013904223u + j;
                acc = (acc & 0x100u) != 0u ? acc ^ (i << 4) : acc;
            }
        check(out7[0] == acc, "k07 lane 0", seed);
    }
    {  // k08: default and alternative launches (1 to 4 waves per group): per-group direct sums
        const auto in = u32s(768, seed, 0);
        const std::uint32_t launches[4][2] = {{64, 12}, {32, 24}, {96, 8}, {128, 6}};
        for (const auto& l : launches) {
            auto out = u32s(32, seed, 1);
            const auto before = out;
            ref_k08_lds_reduce(K08Args{768, l[0]}, in, std::span<std::uint32_t>(out), grid1d(l[1], l[0]));
            bool ok = true;
            for (std::uint32_t gx = 0; gx < 32; ++gx) {
                std::uint32_t sum = 0;
                for (std::uint32_t k = 0; k < l[0] && gx * l[0] + k < 768; ++k)
                    sum += in[gx * l[0] + k];
                ok = ok && out[gx] == (gx < l[1] ? sum : before[gx]);
            }
            check(ok, "k08 per-group sums", static_cast<long long>(l[0]));
        }
    }
    {  // k09: bins match a direct count, total matches the weights
        const auto in = u32s(1000, seed, 0);
        std::vector<std::uint32_t> bins(16);
        ref_k09_atomic_add_global(K09Args{1000, 64}, in, std::span<std::uint32_t>(bins), grid1d(16, 64));
        std::uint32_t total = 0, want_total = 0;
        bool ok = true;
        for (std::uint32_t bin = 0; bin < 16; ++bin) {
            std::uint32_t want = 0;
            for (std::uint32_t v : in)
                want += (v & 15u) == bin ? 1u + (v >> 28) : 0u;
            ok = ok && bins[bin] == want;
            total += bins[bin];
        }
        for (std::uint32_t v : in)
            want_total += 1u + (v >> 28);
        check(ok && total == want_total, "k09 histogram", seed);
    }
    {  // k10: lane-level properties
        const auto in = u32s(256, seed, 0);
        std::vector<std::uint32_t> out(1024);
        ref_k10_wave_builtins(K10Args{64}, in, std::span<std::uint32_t>(out), grid1d(4, 64));
        bool ok = true;
        for (std::uint32_t gid = 0; gid < 256; ++gid) {
            const std::uint32_t base = gid & ~31u, lane = gid & 31u, lid = gid & 63u;
            ok = ok && out[gid * 4] == in[base];
            ok = ok && (((out[gid * 4 + 1] >> lane) & 1u) == (in[gid] & 1u));
            if ((in[gid] & 4u) != 0u) {
                ok = ok && (((out[gid * 4 + 2] >> lane) & 1u) == ((in[gid] >> 3) & 1u));
                for (std::uint32_t l = 0; l < 32; ++l)  // no bit from a lane outside the branch
                    ok = ok && (((out[gid * 4 + 2] >> l) & 1u) == 0u || (in[base + l] & 4u) != 0u);
            } else {
                ok = ok && out[gid * 4 + 2] == 0xFFFFFFFFu;
            }
            if ((in[gid] & 2u) != 0u) {
                const std::uint32_t first = out[gid * 4 + 3];
                ok = ok && first <= lid && (in[(gid & ~63u) + first] & 2u) != 0u && first / 32u == lid / 32u;
            } else {
                ok = ok && out[gid * 4 + 3] == 0xFFFFFFFFu;
            }
        }
        check(ok, "k10 wave properties", seed);
    }
    {  // k11: slot 0 is a permutation of each wave's values; slot 1 reverses (v + lane)
        const auto in = u32s(256, seed, 0);
        std::vector<std::uint32_t> out(768);
        ref_k11_bpermute(K11Args{64}, in, std::span<std::uint32_t>(out), grid1d(4, 64));
        bool ok = true;
        for (std::uint32_t w = 0; w < 8; ++w) {
            std::vector<std::uint32_t> got, want(in.begin() + w * 32, in.begin() + w * 32 + 32);
            for (std::uint32_t l = 0; l < 32; ++l) {
                got.push_back(out[(w * 32 + l) * 3]);
                ok = ok && out[(w * 32 + l) * 3 + 1] == in[w * 32 + 31 - l] + (31 - l);
                ok = ok && out[(w * 32 + l) * 3 + 2] ==
                               ((l & 1u) == 0u ? in[w * 32 + ((l + 2) & 31u)] ^ 0xA5A5A5A5u : 0xFFFFFFFFu);
            }
            std::sort(got.begin(), got.end());
            std::sort(want.begin(), want.end());
            ok = ok && got == want;
        }
        check(ok, "k11 permutations", seed);
    }
    {  // k12
        const auto in = u32s(250, seed, 0);
        std::vector<std::uint32_t> out(500);
        std::vector<float> outf(250);
        const K12Args a{K12Params{2654435761u, 12345u, 7, 0.5f}, 250, 64};
        ref_k12_struct_kernarg(a, in, std::span<std::uint32_t>(out), std::span<float>(outf), grid1d(4, 64));
        bool ok = true;
        for (std::size_t i = 0; i < 250; ++i)
            ok = ok && out[i * 2] == in[i] * 2654435761u + 12345u &&
                 outf[i] == static_cast<float>(in[i] & 0xFFFFu) / 2.0f;
        check(ok, "k12 struct kernarg", seed);
    }
    {  // k13: the transform inverts back to the input; every element written once
        const auto in = u32s(777, seed, 0);
        std::vector<std::uint32_t> out(777, 0xFFFFFFFFu);
        ref_k13_multi_dim(K13Args{37, 21, 8, 8}, in, std::span<std::uint32_t>(out), Grid{{5, 3, 1}, {8, 8, 1}});
        bool ok = true;
        for (std::uint32_t y = 0; y < 21; ++y)
            for (std::uint32_t x = 0; x < 37; ++x)
                ok = ok && out[x * 21 + y] - (x << 16) - y == in[y * 37 + x];
        check(ok, "k13 transpose", seed);
    }
    {  // k14: back is the f16 value, within half an f16 ulp of the input
        std::vector<float> in(256), back(256);
        std::vector<std::uint16_t> h(256), sq(256);
        gen_f32(std::span<float>(in), seed, 0, -6, 6, true);
        ref_k14_f16_convert(K14Args{256, 64}, in, std::span<std::uint16_t>(h), std::span<float>(back),
                            std::span<std::uint16_t>(sq), grid1d(4, 64));
        bool ok = true;
        for (std::size_t i = 0; i < 256; ++i) {
            ok = ok && back[i] == f16_to_f32(h[i]);
            ok = ok && std::fabs(back[i] - in[i]) <= std::fabs(in[i]) * std::ldexp(1.0f, -11);
            ok = ok && (sq[i] & 0x7C00u) != 0u && (sq[i] & 0x7C00u) != 0x7C00u;  // normal f16
        }
        check(ok, "k14 conversions", seed);
    }
    {  // k04: slots that have an exact closed form
        std::vector<float> a(256), b(256), c(256), out(2048);
        gen_f32(std::span<float>(a), seed, 0, -1, 1, true);
        gen_f32(std::span<float>(b), seed, 1, -1, 1, true);
        gen_f32(std::span<float>(c), seed, 2, -1, 1, false);
        ref_k04_f32_alu(K04Args{256, 64}, a, b, c, std::span<float>(out), grid1d(4, 64));
        bool ok = true;
        for (std::size_t i = 0; i < 256; ++i) {
            const double exact = std::fabs(static_cast<double>(a[i])) * std::fabs(static_cast<double>(b[i])) + c[i];
            ok = ok && ulp_distance(out[i * 8], static_cast<float>(exact)) == 0;  // fma: one rounding
            ok = ok && out[i * 8 + 1] == (a[i] < b[i] ? a[i] : b[i]) && out[i * 8 + 2] == (a[i] < b[i] ? b[i] : a[i]);
            ok = ok && ((out[i * 8 + 5] > 0.0f) == (a[i] > 0.0f));
        }
        check(ok, "k04 fma/min/max/copysign", seed);
    }
}

}  // namespace

int main()
{
    test_helpers();
    test_known_vectors();
    for (std::uint32_t seed = 1; seed <= 3; ++seed)
        test_kernels(seed);
    std::printf("ref_selftest: %s (%d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL", g_failures);
    return g_failures == 0 ? 0 : 1;
}
