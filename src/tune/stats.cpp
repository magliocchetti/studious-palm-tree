// Run-level statistics (see vi/tune/stats.h for the formulas and their sources).
#include "vi/tune/stats.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <stdexcept>

namespace vi::tune::stats {

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
}

double sign_flip_p(std::span<const double> diffs) {
  const size_t n = diffs.size();
  if (n == 0) return 1.0;
  if (n > 24) throw std::invalid_argument("sign_flip_p: more than 24 pairs (exact enumeration only)");
  double observed = 0, scale = 0;
  for (double d : diffs) {
    observed += d;
    scale += std::fabs(d);
  }
  observed = std::fabs(observed);
  const double tol = 1e-12 * std::max(1.0, scale);
  const uint64_t total = uint64_t{1} << n;
  uint64_t extreme = 0;
  for (uint64_t mask = 0; mask < total; ++mask) {
    double s = 0;
    for (size_t i = 0; i < n; ++i) s += ((mask >> i) & 1u) ? -diffs[i] : diffs[i];
    if (std::fabs(s) >= observed - tol) ++extreme;
  }
  return static_cast<double>(extreme) / static_cast<double>(total);
}

std::vector<double> walsh_averages(std::span<const double> diffs) {
  std::vector<double> w;
  w.reserve(diffs.size() * (diffs.size() + 1) / 2);
  for (size_t i = 0; i < diffs.size(); ++i)
    for (size_t j = i; j < diffs.size(); ++j) w.push_back((diffs[i] + diffs[j]) / 2.0);
  std::sort(w.begin(), w.end());
  return w;
}

double median(std::vector<double> v) {
  if (v.empty()) return kNaN;
  std::sort(v.begin(), v.end());
  const size_t n = v.size();
  return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

std::vector<uint64_t> signed_rank_counts(uint32_t n) {
  const size_t max_sum = static_cast<size_t>(n) * (n + 1) / 2;
  std::vector<uint64_t> c(max_sum + 1, 0);
  c[0] = 1;
  // Subset-sum DP over the ranks 1..n: each rank is either in T+ or not.
  for (uint32_t r = 1; r <= n; ++r)
    for (size_t s = max_sum; s >= r; --s) c[s] += c[s - r];
  return c;
}

HodgesLehmann hodges_lehmann(std::span<const double> diffs, double target_confidence, CiPolicy policy) {
  HodgesLehmann h;
  h.n = static_cast<uint32_t>(diffs.size());
  if (diffs.empty()) {
    h.shift = h.lo = h.hi = kNaN;
    return h;
  }
  const std::vector<double> w = walsh_averages(diffs);
  h.shift = median(w);
  h.lo = w.front();
  h.hi = w.back();
  const uint32_t n = h.n;
  if (n > 60) return h;  // 2^n would overflow the exact counts; not used by vi_tune (reps are small)
  const auto counts = signed_rank_counts(n);
  const uint32_t m = static_cast<uint32_t>(w.size());
  const double total = std::ldexp(1.0, static_cast<int>(n));
  // tail[t] = P0(T+ >= t)
  std::vector<double> tail(m + 2, 0.0);
  for (int64_t t = m; t >= 0; --t) tail[static_cast<size_t>(t)] = tail[static_cast<size_t>(t) + 1] + static_cast<double>(counts[static_cast<size_t>(t)]) / total;
  std::optional<uint32_t> chosen;
  for (uint32_t t = m; t >= 1; --t) {
    const uint32_t c = m + 1 - t;
    if (c > m + 1 - c) break;  // the interval would be empty
    const double conf = 1.0 - 2.0 * tail[t];
    if (conf <= 0) break;
    if (policy == CiPolicy::LargestAtMost) {
      if (conf <= target_confidence + 1e-12) {
        chosen = t;
        break;
      }
    } else {
      if (conf >= target_confidence - 1e-12) chosen = t;
      else break;
    }
  }
  if (!chosen) {
    // SmallestAtLeast with nothing reaching the target: report the widest interval with its real level.
    h.c = 1;
    h.confidence = 1.0 - 2.0 * tail[m];
    h.interval = false;
    return h;
  }
  h.c = m + 1 - *chosen;
  h.lo = w[h.c - 1];
  h.hi = w[m - h.c];
  h.confidence = 1.0 - 2.0 * tail[*chosen];
  h.interval = true;
  return h;
}

HolmResult holm(std::span<const double> p, double alpha) {
  const size_t m = p.size();
  HolmResult r;
  r.adjusted.assign(m, 1.0);
  r.reject.assign(m, false);
  std::vector<size_t> order(m);
  std::iota(order.begin(), order.end(), size_t{0});
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return p[a] < p[b]; });
  double running = 0;
  bool still_rejecting = true;
  for (size_t i = 0; i < m; ++i) {
    const size_t idx = order[i];
    const double factor = static_cast<double>(m - i);
    running = std::max(running, std::min(1.0, factor * p[idx]));
    r.adjusted[idx] = running;
    if (still_rejecting && p[idx] <= alpha / factor) r.reject[idx] = true;
    else still_rejecting = false;
  }
  return r;
}

std::vector<double> ranks(std::span<const double> v) {
  const size_t n = v.size();
  std::vector<size_t> order(n);
  std::iota(order.begin(), order.end(), size_t{0});
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return v[a] < v[b]; });
  std::vector<double> r(n, 0.0);
  size_t i = 0;
  while (i < n) {
    size_t j = i;
    while (j + 1 < n && v[order[j + 1]] == v[order[i]]) ++j;
    const double avg = (static_cast<double>(i) + static_cast<double>(j)) / 2.0 + 1.0;
    for (size_t k = i; k <= j; ++k) r[order[k]] = avg;
    i = j + 1;
  }
  return r;
}

double spearman_rho(std::span<const double> x, std::span<const double> y) {
  if (x.size() != y.size() || x.size() < 2) return kNaN;
  const auto rx = ranks(x);
  const auto ry = ranks(y);
  const double n = static_cast<double>(x.size());
  double mx = 0, my = 0;
  for (size_t i = 0; i < rx.size(); ++i) {
    mx += rx[i];
    my += ry[i];
  }
  mx /= n;
  my /= n;
  double sxy = 0, sxx = 0, syy = 0;
  for (size_t i = 0; i < rx.size(); ++i) {
    sxy += (rx[i] - mx) * (ry[i] - my);
    sxx += (rx[i] - mx) * (rx[i] - mx);
    syy += (ry[i] - my) * (ry[i] - my);
  }
  if (sxx <= 0 || syy <= 0) return kNaN;
  return sxy / std::sqrt(sxx * syy);
}

uint64_t uniform_below(std::mt19937_64& rng, uint64_t bound) {
  if (bound <= 1) return 0;
  // Values below `threshold` would bias the modulo; (2^64 - bound) mod bound computed in unsigned arithmetic.
  const uint64_t threshold = (0 - bound) % bound;
  while (true) {
    const uint64_t r = rng();
    if (r >= threshold) return r % bound;
  }
}

std::vector<uint32_t> random_permutation(std::mt19937_64& rng, uint32_t n) {
  std::vector<uint32_t> v(n);
  std::iota(v.begin(), v.end(), 0u);
  for (uint32_t i = n; i > 1; --i) {
    const uint64_t j = uniform_below(rng, i);
    std::swap(v[i - 1], v[static_cast<size_t>(j)]);
  }
  return v;
}

json::Value to_json(const Comparison& c) {
  json::Value o = json::Value::object();
  o["config_id"] = c.config_id;
  o["pairs"] = c.pairs;
  o["sign_flip_p"] = c.sign_flip_p;
  o["holm_p"] = c.holm_p;
  o["significant"] = c.significant;
  o["verdict"] = c.verdict;
  json::Value hl = json::Value::object();
  hl["shift"] = std::isfinite(c.hl.shift) ? json::Value(c.hl.shift) : json::Value();
  hl["lo"] = std::isfinite(c.hl.lo) ? json::Value(c.hl.lo) : json::Value();
  hl["hi"] = std::isfinite(c.hl.hi) ? json::Value(c.hl.hi) : json::Value();
  hl["confidence"] = c.hl.confidence;
  hl["order_statistic_c"] = c.hl.c;
  hl["interval_meets_policy"] = c.hl.interval;
  o["hodges_lehmann"] = std::move(hl);
  return o;
}

}  // namespace vi::tune::stats
