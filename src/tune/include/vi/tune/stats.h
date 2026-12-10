#pragma once
// Run-level statistics for vi_tune sweeps (docs/PHASE1_DESIGN.md "tune_core" (i)). The RUN is the unit (frames are
// autocorrelated); a candidate is compared with the baseline paired by randomized block.
//
// Sources of the formulas:
//   * Exact paired sign-flip (randomization) test: under H0 each paired difference is equally likely to have either
//     sign, so the two-sided p is the fraction of the 2^n sign assignments whose |sum| is at least the observed
//     |sum| (R. A. Fisher, "The Design of Experiments", 1935, ch. III; P. Good, "Permutation, Parametric and
//     Bootstrap Tests of Hypotheses", 3rd ed., Springer 2005). With n differences the smallest attainable p is
//     2 / 2^n: 2/32 = 0.0625 for n = 5 (never below 0.05) and 2/64 = 0.03125 for n = 6 (design (i)).
//   * Hodges-Lehmann one-sample shift: the median of the n(n+1)/2 Walsh averages (d_i + d_j)/2, i <= j, and the
//     distribution-free confidence interval [W(C), W(M+1-C)] with C = M + 1 - t, where t is the upper critical value
//     of the Wilcoxon signed-rank statistic T+ (exact null distribution: every subset of {1..n} equally likely) and
//     the achieved confidence is 1 - 2 P0(T+ >= t) (M. Hollander, D. A. Wolfe, E. Chicken, "Nonparametric
//     Statistical Methods", 3rd ed., Wiley 2014, ch. 3). For n = 6 the [min, max] interval (t = 21) has 62/64 =
//     96.9 % and [W(2), W(20)] (t = 20) has 60/64 = 93.75 %.
//   * Holm step-down correction: sort p ascending; reject H(i) while p(i) <= alpha / (m - i + 1); adjusted
//     p(i) = max_{j <= i} min(1, (m - j + 1) p(j)) (S. Holm, "A simple sequentially rejective multiple test
//     procedure", Scandinavian Journal of Statistics 6:65-70, 1979).
//   * Spearman's rank correlation: the Pearson correlation of the ranks, ties given their average rank
//     (C. Spearman, American Journal of Psychology 15:72-101, 1904).
//   * Randomized blocks: a Fisher-Yates shuffle driven by std::mt19937_64 (whose output sequence the C++ standard
//     fixes, [rand.predef]) with rejection sampling, so a seed gives the same plan with any standard library.
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "vi/core/json.h"

namespace vi::tune::stats {

// Exact two-sided sign-flip p over all 2^n assignments (n <= 24). Zero differences contribute 0 to every sum.
// Returns 1 for n == 0. Ties with the observed |sum| count as "at least as extreme" (relative tolerance 1e-12).
double sign_flip_p(std::span<const double> diffs);

// The n(n+1)/2 Walsh averages, ascending.
std::vector<double> walsh_averages(std::span<const double> diffs);
double median(std::vector<double> v);  // mean of the two middle values for an even count; NaN when empty

// Exact null distribution of the Wilcoxon signed-rank statistic T+ for n (counts of each value 0..n(n+1)/2; the
// counts sum to 2^n).
std::vector<uint64_t> signed_rank_counts(uint32_t n);

enum class CiPolicy : uint8_t {
  LargestAtMost,   // largest achievable confidence <= target (the design's literal rule; default)
  SmallestAtLeast  // smallest achievable confidence >= target (conservative); [min, max] when none reaches it
};

struct HodgesLehmann {
  uint32_t n = 0;
  double shift = 0;        // median of the Walsh averages
  double lo = 0, hi = 0;   // W(C), W(M+1-C)
  uint32_t c = 0;          // order statistic index C (1-based)
  double confidence = 0;   // achieved level, e.g. 0.9375
  bool interval = false;   // false: no interval meets the policy (n too small) -> lo/hi are the Walsh extremes
};
HodgesLehmann hodges_lehmann(std::span<const double> diffs, double target_confidence = 0.95,
                             CiPolicy policy = CiPolicy::LargestAtMost);

struct HolmResult {
  std::vector<double> adjusted;  // per input index
  std::vector<bool> reject;      // per input index
};
HolmResult holm(std::span<const double> p, double alpha = 0.05);

// Average ranks (1-based), ties averaged.
std::vector<double> ranks(std::span<const double> v);
// NaN when fewer than 2 points or a constant input.
double spearman_rho(std::span<const double> x, std::span<const double> y);

// Uniform integer in [0, bound) from mt19937_64 by rejection (no implementation-defined distribution).
uint64_t uniform_below(std::mt19937_64& rng, uint64_t bound);
// Fisher-Yates (Durstenfeld) shuffle of [0, n).
std::vector<uint32_t> random_permutation(std::mt19937_64& rng, uint32_t n);

// Comparison of one candidate with the baseline, paired by block. `diffs` = candidate - baseline of the objective
// expressed so that larger is better.
struct Comparison {
  std::string config_id;
  uint32_t pairs = 0;
  double sign_flip_p = 1;
  double holm_p = 1;
  bool significant = false;
  HodgesLehmann hl;
  std::string verdict;  // "better", "worse", "indistinguishable", "insufficient"
};
json::Value to_json(const Comparison& c);

}  // namespace vi::tune::stats
