// vi/refrender/report_attribution.h: which latency-SDK frame reports may be attributed to the id they carry. The
// sequences are the XeLL report arrays (m_frame_id, m_sim_start_ts as libxell returned them; xell.h:214 documents the
// unit as ns) dumped per poll on this machine when test_feat_xefg_window's all_features_together_legacy_barriers
// failed (2026-12-11): libxell returned frame 1's report under id 0 next to frame 0's own, and in another run frame
// 16's report under id 0. No GPU or SDK needed.
#include <cstdint>
#include <vector>

#include "vi/core/test.h"
#include "vi/refrender/report_attribution.h"

using vi::refrender::plausible_reports;
using vi::refrender::ReportStamp;

namespace {

std::vector<bool> keep(const std::vector<ReportStamp>& r) { return plausible_reports(r); }

}  // namespace

VI_TEST(clean_reports_newest_first_are_all_plausible) {
  std::vector<ReportStamp> r;
  for (uint32_t id = 63; id + 1 > 0; --id) r.push_back({id, 1000 + 16ull * id});  // array newest first, as libxell
  for (bool k : keep(r)) VI_CHECK(k);
}

VI_TEST(two_reports_with_one_id_are_both_rejected) {
  // Poll 2 of the failing run: [60]0@12242466 [62]0@12242452 (the second is frame 1's report, labelled 0).
  const auto k = keep({{0, 12242466}, {0, 12242452}});
  VI_CHECK(!k[0]);
  VI_CHECK(!k[1]);
  // Poll 3: [0]2@12242480 [61]0@12242466 [63]0@12242452: only frame 2 is attributable.
  const auto k3 = keep({{2, 12242480}, {0, 12242466}, {0, 12242452}});
  VI_CHECK(k3[0]);
  VI_CHECK(!k3[1]);
  VI_CHECK(!k3[2]);
}

VI_TEST(an_id_out_of_time_order_is_rejected) {
  // The other failing run, poll 17: frames 1..15 in order, then id 0 carrying the newest timestamp (frame 16's).
  std::vector<ReportStamp> r;
  for (uint32_t id = 1; id <= 15; ++id) r.push_back({id, 100ull * id});
  r.push_back({0, 1600});
  const auto k = keep(r);
  for (size_t i = 0; i + 1 < r.size(); ++i) VI_CHECK(k[i]);
  VI_CHECK(!k.back());
  // Once frame 17 follows, frames 1..15 and 17 stay plausible and the mislabelled 0 does not.
  r.push_back({17, 1700});
  const auto k2 = keep(r);
  VI_CHECK(!k2[15]);
  VI_CHECK(k2[16]);
  VI_CHECK(k2[14]);
}

VI_TEST(identical_repeats_and_empty_input) {
  VI_CHECK(keep({}).empty());
  // The same report twice (same id and time) is not a conflict.
  const auto k = keep({{5, 50}, {5, 50}, {6, 60}});
  VI_CHECK(k[2]);
  VI_CHECK(k[0] || k[1]);
}
