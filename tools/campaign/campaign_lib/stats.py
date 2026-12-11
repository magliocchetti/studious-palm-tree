"""Statistics used by the campaign, matching the definitions of the C++ code it reports next to.

Paired comparisons (M2, M3, M10 re-analysis) use the same estimators as vi_tune sweeps:
  * Hodges-Lehmann one-sample shift = median of the n(n+1)/2 Walsh averages, with the distribution-free interval
    [W(C), W(M+1-C)] from the exact null distribution of the Wilcoxon signed-rank statistic, choosing the largest
    achievable confidence <= 95 % (vi_tune's default policy "largest_at_most_0.95"):
    src/tune/include/vi/tune/stats.h:11-16 and src/tune/stats.cpp:64-112 (Hollander, Wolfe & Chicken,
    "Nonparametric Statistical Methods", 3rd ed., ch. 3).
  * exact two-sided sign-flip p over all 2^n sign assignments, ties within a relative 1e-12 counted as extreme:
    src/tune/stats.cpp:17-36 (Fisher 1935; Good 2005).
Frame-time metrics use src/core/frame_stats.cpp:9-61 (nearest-rank percentiles; "1 % low" = 1000 / mean of the
slowest ceil(1 % of n) frame times). In-process display intervals and repeated-vblank gaps follow refrender's own
summary rule, src/refrender/renderer.cpp:1342-1367; the hitch rule is vi_tune's (src/tune/scoring.cpp score_run: an
interval longer than 1.5 x the run's median).
"""
from __future__ import annotations

import math
from typing import Iterable, Sequence

# ---- paired statistics ---------------------------------------------------------------------------------------------


def walsh_averages(diffs: Sequence[float]) -> list[float]:
    """The n(n+1)/2 averages (d_i + d_j) / 2 for i <= j, ascending (stats.cpp:38-45)."""
    w = [(diffs[i] + diffs[j]) / 2.0 for i in range(len(diffs)) for j in range(i, len(diffs))]
    w.sort()
    return w


def median(values: Iterable[float]) -> float:
    """Mean of the two middle values for an even count; NaN when empty (stats.cpp:47-52)."""
    v = sorted(values)
    n = len(v)
    if n == 0:
        return math.nan
    return v[n // 2] if n % 2 else (v[n // 2 - 1] + v[n // 2]) / 2.0


def signed_rank_counts(n: int) -> list[int]:
    """Exact null distribution of the Wilcoxon T+ for n: counts of each value 0..n(n+1)/2, summing to 2^n
    (stats.cpp:54-62, subset-sum over the ranks 1..n)."""
    max_sum = n * (n + 1) // 2
    c = [0] * (max_sum + 1)
    c[0] = 1
    for r in range(1, n + 1):
        for s in range(max_sum, r - 1, -1):
            c[s] += c[s - r]
    return c


def hodges_lehmann(diffs: Sequence[float], target_confidence: float = 0.95) -> dict:
    """Hodges-Lehmann shift and exact interval, policy "largest achievable confidence <= target"
    (stats.cpp:64-112, CiPolicy::LargestAtMost). Returns n, shift, lo, hi, c (1-based order statistic), confidence
    and interval (False when no interval meets the policy: lo/hi are then the Walsh extremes)."""
    n = len(diffs)
    if n == 0:
        return {"n": 0, "shift": None, "lo": None, "hi": None, "c": 0, "confidence": 0.0, "interval": False}
    w = walsh_averages(diffs)
    out = {"n": n, "shift": median(w), "lo": w[0], "hi": w[-1], "c": 0, "confidence": 0.0, "interval": False}
    if n > 60:  # the C++ code stops here too (2^n overflows its exact counts)
        return out
    counts = signed_rank_counts(n)
    m = len(w)
    total = math.ldexp(1.0, n)
    tail = [0.0] * (m + 2)  # tail[t] = P0(T+ >= t)
    for t in range(m, -1, -1):
        tail[t] = tail[t + 1] + counts[t] / total
    chosen = None
    for t in range(m, 0, -1):
        c = m + 1 - t
        if c > m + 1 - c:  # the interval would be empty
            break
        conf = 1.0 - 2.0 * tail[t]
        if conf <= 0:
            break
        if conf <= target_confidence + 1e-12:
            chosen = t
            break
    if chosen is None:
        out.update(c=1, confidence=1.0 - 2.0 * tail[m], interval=False)
        return out
    c = m + 1 - chosen
    out.update(lo=w[c - 1], hi=w[m - c], c=c, confidence=1.0 - 2.0 * tail[chosen], interval=True)
    return out


def sign_flip_p(diffs: Sequence[float]) -> float:
    """Exact two-sided sign-flip p (stats.cpp:17-36). 1.0 for n == 0; n <= 24."""
    n = len(diffs)
    if n == 0:
        return 1.0
    if n > 24:
        raise ValueError("sign_flip_p: more than 24 pairs (exact enumeration only)")
    observed = abs(sum(diffs))
    scale = sum(abs(d) for d in diffs)
    tol = 1e-12 * max(1.0, scale)
    extreme = 0
    for mask in range(1 << n):
        s = 0.0
        for i, d in enumerate(diffs):
            s += -d if (mask >> i) & 1 else d
        if abs(s) >= observed - tol:
            extreme += 1
    return extreme / float(1 << n)


def paired(a: Sequence[float | None], b: Sequence[float | None]) -> dict:
    """Paired comparison of B against A by block: diffs = B - A over blocks where both values are finite."""
    diffs = [float(y) - float(x) for x, y in zip(a, b)
             if x is not None and y is not None and math.isfinite(x) and math.isfinite(y)]
    hl = hodges_lehmann(diffs)
    return {"diffs_b_minus_a": diffs, "pairs": len(diffs), "hodges_lehmann": hl,
            "sign_flip_p": sign_flip_p(diffs) if diffs else None,
            "min_attainable_p": (2.0 / (1 << len(diffs))) if diffs else None,
            "median_a": _finite_or_none(median([x for x in a if _finite(x)])),
            "median_b": _finite_or_none(median([y for y in b if _finite(y)]))}


def _finite(x) -> bool:
    return x is not None and isinstance(x, (int, float)) and math.isfinite(x)


def _finite_or_none(x: float) -> float | None:
    return x if _finite(x) else None


# ---- frame-time statistics (src/core/frame_stats.cpp) ------------------------------------------------------------


def percentile_sorted(sorted_ms: Sequence[float], p: float) -> float:
    """Nearest rank: x[ceil(p/100 * n) - 1], with frame_stats.cpp's -1e-9 guard (frame_stats.cpp:9-17)."""
    if not sorted_ms:
        return 0.0
    p = min(max(p, 0.0), 100.0)
    rank = math.ceil(p * len(sorted_ms) / 100.0 - 1e-9)
    idx = 0 if rank < 1 else min(len(sorted_ms) - 1, int(rank) - 1)
    return sorted_ms[idx]


def tail_count(n: int, pct: float) -> int:
    """Frames a pct-% low averages: ceil(pct/100 * n) clamped to [1, n]; 0 for n == 0 (frame_stats.cpp:19-22, 83-87)."""
    if n == 0:
        return 0
    return min(max(int(math.ceil(min(max(pct, 0.0), 100.0) / 100.0 * n - 1e-9)), 1), n)


def tail_sufficient(n: int, pct: float, min_tail: int = 20) -> bool:
    """frame_stats.h: a low is reported only when its tail holds >= 20 frames."""
    return n > 0 and tail_count(n, pct) >= min_tail


def frame_time_stats(frame_ms: Iterable[float]) -> dict:
    """compute_frame_time_stats (frame_stats.cpp:32-61): non-finite and negative samples are ignored."""
    v = sorted(x for x in frame_ms if isinstance(x, (int, float)) and math.isfinite(x) and x >= 0.0)
    if not v:
        return {"count": 0, "mean_ms": None, "p50_ms": None, "p99_ms": None, "max_ms": None, "avg_fps": None,
                "low_1pct_fps": None, "low_1pct_sufficient": False, "low_01pct_fps": None}
    n = len(v)
    mean = sum(v) / n

    def fps(ms: float) -> float:
        return 1000.0 / ms if ms > 0 else 0.0

    def mean_of_slowest(fraction_pct: float) -> float:
        k = tail_count(n, fraction_pct)
        return sum(v[n - k:]) / k

    return {"count": n, "mean_ms": mean, "p50_ms": percentile_sorted(v, 50.0), "p99_ms": percentile_sorted(v, 99.0),
            "max_ms": v[-1], "avg_fps": fps(mean), "low_1pct_fps": fps(mean_of_slowest(1.0)),
            "low_1pct_sufficient": tail_sufficient(n, 1.0), "low_01pct_fps": fps(mean_of_slowest(0.1))}


def hitch_rate(intervals_ms: Sequence[float]) -> dict:
    """vi_tune's hitch rule (src/tune/scoring.cpp score_run, `d > 1.5 * med`): fraction of intervals longer than
    1.5 x the run's median."""
    v = [x for x in intervals_ms if math.isfinite(x)]
    if not v:
        return {"intervals": 0, "hitches": 0, "rate": None, "median_ms": None}
    med = median(v)
    hitches = sum(1 for d in intervals_ms if d > 1.5 * med)
    return {"intervals": len(intervals_ms), "hitches": hitches, "rate": hitches / len(intervals_ms), "median_ms": med}


# ---- refrender frames_inproc.csv -----------------------------------------------------------------------------------


def _int_or_none(text: str | None) -> int | None:
    if text is None or text == "":
        return None
    return int(text)


def app_cadence_ms(rows: Sequence[dict], qpc_frequency: int) -> list[float]:
    """App cadence: deltas of qpc_frame_start between consecutive measured frames (renderer.cpp:1333)."""
    out = []
    for prev, cur in zip(rows, rows[1:]):
        out.append((int(cur["qpc_frame_start"]) - int(prev["qpc_frame_start"])) * 1000.0 / qpc_frequency)
    return out


def display_intervals(rows: Sequence[dict], qpc_frequency: int) -> dict:
    """DXGI frame-statistics display intervals and repeated-vblank gaps, exactly as refrender summarises them
    (renderer.cpp:1342-1367): only rows with present count, present refresh count and sync QPC are samples; a row whose
    present count equals the previous sample's is skipped; a monotonic pair whose refresh delta exceeds its present
    delta is a repeated-vblank gap; a pair with exactly one new present and a later sync time is an interval."""
    intervals: list[float] = []
    repeated = samples = 0
    prev = None
    for r in rows:
        pc = _int_or_none(r.get("dxgi_present_count"))
        rc = _int_or_none(r.get("dxgi_present_refresh_count"))
        sq = _int_or_none(r.get("dxgi_sync_qpc"))
        if pc is None or rc is None or sq is None:  # renderer.cpp:1350 tests std::optional::has_value (empty CSV cell)
            continue
        samples += 1
        if prev is not None and pc == prev[0]:
            continue
        if prev is not None and pc > prev[0] and rc >= prev[1]:
            dp, dr = pc - prev[0], rc - prev[1]
            if dr > dp:
                repeated += 1
            if dp == 1 and sq > prev[2]:
                intervals.append((sq - prev[2]) * 1000.0 / qpc_frequency)
        prev = (pc, rc, sq)
    return {"samples": samples, "gaps_with_repeated_vblank": repeated, "intervals_ms": intervals}


# ---- rank correlation ----------------------------------------------------------------------------------------------


def ranks(v: Sequence[float]) -> list[float]:
    """Average ranks (1-based), ties averaged (stats.cpp:135-150)."""
    order = sorted(range(len(v)), key=lambda i: v[i])
    r = [0.0] * len(v)
    i = 0
    while i < len(order):
        j = i
        while j + 1 < len(order) and v[order[j + 1]] == v[order[i]]:
            j += 1
        avg = (i + j) / 2.0 + 1.0
        for k in range(i, j + 1):
            r[order[k]] = avg
        i = j + 1
    return r


def spearman_rho(x: Sequence[float], y: Sequence[float]) -> float | None:
    """Pearson correlation of the average ranks (stats.cpp:152-172); None for < 2 points or a constant input."""
    if len(x) != len(y) or len(x) < 2:
        return None
    rx, ry = ranks(x), ranks(y)
    mx, my = sum(rx) / len(rx), sum(ry) / len(ry)
    sxy = sum((a - mx) * (b - my) for a, b in zip(rx, ry))
    sxx = sum((a - mx) ** 2 for a in rx)
    syy = sum((b - my) ** 2 for b in ry)
    if sxx <= 0 or syy <= 0:
        return None
    return sxy / math.sqrt(sxx * syy)
