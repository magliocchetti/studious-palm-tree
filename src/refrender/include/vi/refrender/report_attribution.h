#pragma once
// Which per-frame reports of a latency SDK can be attributed to the frame id they carry.
//
// XeLL's xellGetFramesReports ("Get frame stats for debugging purpose", third_party/xess/inc/xell/xell.h:230-236)
// returns the last 64 frame reports, and libxell sometimes labels a report with the wrong frame id: with XeSS-FG on,
// a report with frame 1's (or frame 16's) timestamps came back as frame 0, next to frame 0's own report
// (refrender test_feat_xefg_window, about 1 run in 25 on this machine, 2026-12-11). The frame ids the renderer gives
// the SDK rise with time, so a report is plausible only when its id agrees with the time order of the others:
//   * an id carried by two reports with different timestamps is ambiguous: neither is plausible;
//   * of the rest, sorted by timestamp, only the longest run of strictly rising ids is plausible (the reports that
//     break the order are the mislabelled ones; on a tie the earliest-ending run wins, deterministically).
// Header-only and SDK-independent, so the rule is unit-tested without the SDK (test_refrender_report_attribution).
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <span>
#include <vector>

namespace vi::refrender {

struct ReportStamp {
  uint32_t frame_id = 0;
  uint64_t timestamp = 0;  // a monotonic time of the frame (XeLL: m_sim_start_ts)
};

// keep[i] is true when reports[i] may be attributed to reports[i].frame_id (input order is preserved).
inline std::vector<bool> plausible_reports(std::span<const ReportStamp> reports) {
  const size_t n = reports.size();
  std::vector<size_t> order(n);
  std::iota(order.begin(), order.end(), size_t{0});
  std::stable_sort(order.begin(), order.end(),
                   [&](size_t a, size_t b) { return reports[a].timestamp < reports[b].timestamp; });
  std::vector<bool> unambiguous(n, true);
  for (size_t i = 0; i < n; ++i)
    for (size_t j = 0; j < n; ++j)
      if (i != j && reports[i].frame_id == reports[j].frame_id && reports[i].timestamp != reports[j].timestamp)
        unambiguous[i] = false;
  // Longest strictly rising id run over the time order (n is at most 64 for XeLL: quadratic is fine).
  std::vector<size_t> len(n, 0), from(n, SIZE_MAX);
  size_t best = SIZE_MAX;
  for (size_t k = 0; k < n; ++k) {
    const size_t i = order[k];
    if (!unambiguous[i]) continue;
    len[k] = 1;
    for (size_t m = 0; m < k; ++m) {
      const size_t j = order[m];
      if (unambiguous[j] && len[m] > 0 && reports[j].frame_id < reports[i].frame_id && len[m] + 1 > len[k]) {
        len[k] = len[m] + 1;
        from[k] = m;
      }
    }
    if (best == SIZE_MAX || len[k] > len[best]) best = k;
  }
  std::vector<bool> keep(n, false);
  for (size_t k = best; k != SIZE_MAX; k = from[k]) keep[order[k]] = true;
  return keep;
}

}  // namespace vi::refrender
