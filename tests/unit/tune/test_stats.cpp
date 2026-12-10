// Run-level statistics on synthetic data with known answers. Fixture values were computed independently with exact
// rational arithmetic (Python fractions: brute force over all 2^6 sign assignments, all 21 Walsh averages and all 64
// subsets of {1..6}); the formulas and their sources are listed in vi/tune/stats.h.
#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>
#include <set>
#include <vector>

#include "vi/core/test.h"
#include "vi/tune/stats.h"

using namespace vi::tune;

namespace {
bool near(double a, double b, double tol = 1e-12) { return std::fabs(a - b) <= tol * std::max(1.0, std::fabs(b)); }
}  // namespace

VI_TEST(stats_sign_flip_minimum_p) {
  // All differences positive: only the all-plus and all-minus assignments reach the observed |sum|.
  const std::vector<double> five{0.3, 1.1, 2.0, 0.7, 1.9};
  const std::vector<double> six{0.3, 1.1, 2.0, 0.7, 1.9, 0.4};
  VI_CHECK_EQ(stats::sign_flip_p(five), 2.0 / 32.0);  // 0.0625: 5 blocks can never reach p < 0.05
  VI_CHECK_EQ(stats::sign_flip_p(six), 2.0 / 64.0);   // 0.03125: 6 blocks can
  // All negative: same (two-sided).
  const std::vector<double> neg{-0.3, -1.1, -2.0, -0.7, -1.9, -0.4};
  VI_CHECK_EQ(stats::sign_flip_p(neg), 2.0 / 64.0);
  // Fixtures (exact enumeration): {-0.5, 1.2, 2.0, 2.4, 3.1, 4.0} -> 4/64; {3, -1, 2, -2, 5, 1} -> 22/64.
  VI_CHECK_EQ(stats::sign_flip_p(std::vector<double>{-0.5, 1.2, 2.0, 2.4, 3.1, 4.0}), 4.0 / 64.0);
  VI_CHECK_EQ(stats::sign_flip_p(std::vector<double>{3, -1, 2, -2, 5, 1}), 22.0 / 64.0);
  // No data / all zero: p = 1.
  VI_CHECK_EQ(stats::sign_flip_p(std::vector<double>{}), 1.0);
  VI_CHECK_EQ(stats::sign_flip_p(std::vector<double>{0, 0, 0}), 1.0);
}

VI_TEST(stats_signed_rank_null_distribution) {
  const auto c3 = stats::signed_rank_counts(3);
  VI_CHECK(c3 == (std::vector<uint64_t>{1, 1, 1, 2, 1, 1, 1}));
  const auto c6 = stats::signed_rank_counts(6);
  VI_CHECK(c6 == (std::vector<uint64_t>{1, 1, 1, 2, 2, 3, 4, 4, 4, 5, 5, 5, 5, 4, 4, 4, 3, 2, 2, 1, 1, 1}));
  VI_CHECK_EQ(std::accumulate(c6.begin(), c6.end(), uint64_t{0}), uint64_t{64});
}

VI_TEST(stats_hodges_lehmann_and_exact_interval) {
  // diffs 1..6: 21 Walsh averages, median 3.5; W(2) = 1.5, W(20) = 5.5.
  const std::vector<double> d{1, 2, 3, 4, 5, 6};
  const auto at_most = stats::hodges_lehmann(d, 0.95, stats::CiPolicy::LargestAtMost);
  VI_CHECK(near(at_most.shift, 3.5));
  VI_CHECK_EQ(at_most.c, 2u);
  VI_CHECK(near(at_most.lo, 1.5) && near(at_most.hi, 5.5));
  VI_CHECK(near(at_most.confidence, 60.0 / 64.0));  // 93.75 %: the largest achievable level <= 95 %
  VI_CHECK(at_most.interval);
  const auto at_least = stats::hodges_lehmann(d, 0.95, stats::CiPolicy::SmallestAtLeast);
  VI_CHECK_EQ(at_least.c, 1u);
  VI_CHECK(near(at_least.lo, 1.0) && near(at_least.hi, 6.0));  // [min, max] Walsh interval
  VI_CHECK(near(at_least.confidence, 62.0 / 64.0));             // 96.9 % (design: "62/64")
  // Irregular fixture: {-0.5, 1.2, 2.0, 2.4, 3.1, 4.0}: HL 2.15, W(2) 0.35, W(20) 3.55, W(1) -0.5, W(21) 4.0.
  const std::vector<double> f{-0.5, 1.2, 2.0, 2.4, 3.1, 4.0};
  const auto h = stats::hodges_lehmann(f);
  VI_CHECK(near(h.shift, 2.15, 1e-12));
  VI_CHECK(near(h.lo, 0.35, 1e-12) && near(h.hi, 3.55, 1e-12));
  const auto h2 = stats::hodges_lehmann(f, 0.95, stats::CiPolicy::SmallestAtLeast);
  VI_CHECK(near(h2.lo, -0.5) && near(h2.hi, 4.0));
  // {3, -1, 2, -2, 5, 1}: HL 1.5, W(2) -1.5, W(20) 4.0.
  const auto h3 = stats::hodges_lehmann(std::vector<double>{3, -1, 2, -2, 5, 1});
  VI_CHECK(near(h3.shift, 1.5) && near(h3.lo, -1.5) && near(h3.hi, 4.0));
  // n = 5: the widest interval has 1 - 2/32 = 93.75 % <= 95 %, so LargestAtMost takes it; SmallestAtLeast cannot reach
  // 95 % and reports the widest interval with interval = false.
  const std::vector<double> five{1, 2, 3, 4, 5};
  const auto h5 = stats::hodges_lehmann(five);
  VI_CHECK_EQ(h5.c, 1u);
  VI_CHECK(near(h5.confidence, 30.0 / 32.0));
  const auto h5b = stats::hodges_lehmann(five, 0.95, stats::CiPolicy::SmallestAtLeast);
  VI_CHECK(!h5b.interval);
  VI_CHECK(near(h5b.confidence, 30.0 / 32.0));
  // Walsh averages and median helpers.
  VI_CHECK_EQ(stats::walsh_averages(d).size(), 21u);
  VI_CHECK(std::isnan(stats::median({})));
  VI_CHECK(stats::median({3, 1, 2}) == 2.0 && stats::median({4, 1, 3, 2}) == 2.5);
}

VI_TEST(stats_holm_ordering) {
  // p = {0.01, 0.04, 0.03, 0.005}, alpha 0.05 (Holm 1979): sorted 0.005 (x4 = 0.02 <= 0.05: reject), 0.01 (x3 = 0.03:
  // reject), 0.03 (x2 = 0.06 > 0.05: stop), 0.04 (not rejected). Adjusted (monotone): 0.02, 0.03, 0.06, 0.06.
  const std::vector<double> p{0.01, 0.04, 0.03, 0.005};
  const auto h = stats::holm(p, 0.05);
  VI_CHECK(h.reject == (std::vector<bool>{true, false, false, true}));
  VI_CHECK(near(h.adjusted[3], 0.02) && near(h.adjusted[0], 0.03) && near(h.adjusted[2], 0.06) && near(h.adjusted[1], 0.06));
  // Once a hypothesis is not rejected, no later (larger) p is rejected even if it would pass its own threshold.
  const auto h2 = stats::holm(std::vector<double>{0.03, 0.03}, 0.05);
  VI_CHECK(!h2.reject[0] && !h2.reject[1]);
  // With 6 blocks the minimum sign-flip p (1/32) survives Holm for one candidate but not for two.
  VI_CHECK(stats::holm(std::vector<double>{2.0 / 64.0}, 0.05).reject[0]);
  VI_CHECK(!stats::holm(std::vector<double>{2.0 / 64.0, 2.0 / 64.0}, 0.05).reject[0]);
}

VI_TEST(stats_spearman) {
  const std::vector<double> x{1, 2, 3, 4, 5};
  VI_CHECK(near(stats::spearman_rho(x, std::vector<double>{2, 4, 6, 8, 10}), 1.0));
  VI_CHECK(near(stats::spearman_rho(x, std::vector<double>{5, 4, 3, 2, 1}), -1.0));
  // Ties get average ranks: y ranks {1.5, 1.5, 3.5, 3.5} -> rho = 4 / sqrt(5 * 4) = 0.894427191...
  VI_CHECK(near(stats::spearman_rho(std::vector<double>{1, 2, 3, 4}, std::vector<double>{1, 1, 2, 2}), 4.0 / std::sqrt(20.0)));
  VI_CHECK(std::isnan(stats::spearman_rho(x, std::vector<double>{1, 1, 1, 1, 1})));
  VI_CHECK(stats::ranks(std::vector<double>{10, 30, 20, 20}) == (std::vector<double>{1, 4, 2.5, 2.5}));
}

VI_TEST(stats_determinism_for_a_fixed_seed) {
  // The engine's sequence is fixed by the C++ standard ([rand.predef]): the 10000th output of a default-constructed
  // mt19937_64 is 9981545732273789042.
  std::mt19937_64 e;
  e.discard(9999);
  VI_CHECK_EQ(e(), 9981545732273789042ull);
  std::mt19937_64 a(42), b(42);
  for (int i = 0; i < 20; ++i) VI_CHECK(stats::random_permutation(a, 6) == stats::random_permutation(b, 6));
  std::mt19937_64 c(42);
  std::set<std::vector<uint32_t>> seen;
  for (int i = 0; i < 200; ++i) {
    auto p = stats::random_permutation(c, 4);
    auto s = p;
    std::sort(s.begin(), s.end());
    VI_CHECK(s == (std::vector<uint32_t>{0, 1, 2, 3}));  // always a permutation
    seen.insert(p);
  }
  VI_CHECK_EQ(seen.size(), 24u);  // all 4! orders occur in 200 draws
  std::mt19937_64 u(7);
  for (int i = 0; i < 1000; ++i) VI_CHECK(stats::uniform_below(u, 6) < 6);
  VI_CHECK_EQ(stats::uniform_below(u, 1), 0u);
}
