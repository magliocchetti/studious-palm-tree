// test_capture_frames: the parts of vi_capture that need no ETW and no PresentMon, over synthetic records:
// the PresentMon-compatible CSV (header rules per tracking flag, cell formatting), the half-open measurement
// windows, summary.json, the stop(drain) criterion and start()'s configuration validation (which refuses before
// any session or file is opened). Correctness only, never timing.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "internal.h"  // src/capture: detail::drain_complete (pure)
#include "vi/capture/capture.h"
#include "vi/capture/frames.h"
#include "vi/core/csv.h"
#include "vi/core/test.h"

using vi::capture::CaptureConfig;
using vi::capture::FrameRecord;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::vector<std::string> names(std::initializer_list<const char*> list) {
  std::vector<std::string> v;
  for (const char* n : list) v.emplace_back(n);
  return v;
}

struct Table {
  std::vector<std::string> header;
  std::vector<std::vector<std::string>> rows;
};

Table read_back(std::string_view text) {
  Table t;
  auto r = vi::csv::read(text, [&](const vi::csv::Row& row) {
    if (t.header.empty()) t.header = row.header.names();
    t.rows.emplace_back(row.fields.begin(), row.fields.end());
    return true;
  });
  VI_REQUIRE(r.has_value());
  if (t.header.empty()) {
    auto h = vi::csv::read_header(text);
    VI_REQUIRE(h.has_value());
    t.header = h->names();
  }
  return t;
}

std::string cell(const Table& t, size_t row, std::string_view column) {
  for (size_t i = 0; i < t.header.size(); ++i) {
    if (t.header[i] == column) return t.rows.at(row).at(i);
  }
  return "<no such column>";
}

FrameRecord app_frame(uint32_t pid, uint64_t chain, uint64_t start, double between_app, double between_presents) {
  FrameRecord r;
  r.application = "game.exe";
  r.process_id = pid;
  r.swap_chain_address = chain;
  r.present_runtime = "DXGI";
  r.present_mode = "Hardware: Independent Flip";
  r.frame_type = "Application";
  r.is_app_frame = true;
  r.displayed = true;
  r.time_in_qpc = start;
  r.present_start_qpc = start;
  r.screen_qpc = start + 50;
  r.ms_between_app_start = between_app;
  r.ms_between_presents = between_presents;
  r.ms_between_display_change = 16.0;
  r.ms_display_latency = 20.0;
  r.ms_cpu_busy = 4.0;
  r.ms_gpu_busy = 8.0;
  return r;
}

}  // namespace

VI_TEST(csv_header_follows_presentmon_flag_rules) {
  CaptureConfig c;  // defaults: display, gpu, input, frame type, app timing; no video, no PC latency
  const auto expected_default = names(
      {"Application", "ProcessID", "SwapChainAddress", "PresentRuntime", "SyncInterval", "PresentFlags",
       "AllowsTearing", "PresentMode", "FrameType", "TimeInQPC", "MsBetweenSimulationStart", "MsBetweenPresents",
       "MsBetweenDisplayChange", "MsInPresentAPI", "MsRenderPresentLatency", "MsUntilDisplayed", "CPUStartQPC",
       "MsBetweenAppStart", "MsCPUBusy", "MsCPUWait", "MsGPULatency", "MsGPUTime", "MsGPUBusy", "MsGPUWait",
       "MsAnimationError", "AnimationTime", "MsFlipDelay", "MsAllInputToPhotonLatency", "MsClickToPhotonLatency",
       "MsInstrumentedLatency"});
  VI_CHECK(vi::capture::frame_csv_header(c, false) == expected_default);

  // Every optional group on: the column order of Tests/Gold/test_case_0.csv:1 (32 columns).
  c.track_gpu_video = true;
  c.track_pc_latency = true;
  const auto all = vi::capture::frame_csv_header(c, false);
  VI_CHECK_EQ(all.size(), size_t{32});
  VI_CHECK_EQ(all[16], std::string("MsPCLatency"));
  VI_CHECK_EQ(all[25], std::string("MsVideoBusy"));

  // Everything optional off: the always-present columns only. MsPCLatency follows the header rule (display).
  CaptureConfig bare;
  bare.track_display = bare.track_gpu = bare.track_gpu_video = bare.track_input = false;
  bare.track_frame_type = bare.track_app_timing = false;
  bare.track_pc_latency = true;
  VI_CHECK(vi::capture::frame_csv_header(bare, false) ==
           names({"Application", "ProcessID", "SwapChainAddress", "PresentRuntime", "SyncInterval", "PresentFlags",
                  "TimeInQPC", "MsBetweenSimulationStart", "MsBetweenPresents", "MsInPresentAPI",
                  "MsRenderPresentLatency", "CPUStartQPC", "MsBetweenAppStart", "MsCPUBusy", "MsCPUWait"}));

  // Extended: the PresentMon columns first, unchanged, then the vi_capture extras.
  const auto ext = vi::capture::frame_csv_header(CaptureConfig{}, true);
  VI_REQUIRE(ext.size() == expected_default.size() + 9);
  VI_CHECK((std::vector<std::string>(ext.begin(), ext.begin() + static_cast<std::ptrdiff_t>(expected_default.size())) ==
            expected_default));
  VI_CHECK_EQ(ext[expected_default.size()], std::string("FrameId"));
  VI_CHECK_EQ(ext.back(), std::string("MsDisplayedTime"));
}

VI_TEST(csv_cells_round_trip) {
  FrameRecord a = app_frame(4242, 0x1A2BULL, UINT64_MAX - 1, 16.5, 16.75);
  a.application = "odd, \"name\".exe";  // RFC 4180 quoting survives the round trip
  a.allows_tearing = true;
  a.sync_interval = -1;
  a.ms_animation_error = kNaN;
  a.ms_pc_latency = kNaN;
  a.frame_id = 7;
  FrameRecord b = app_frame(4242, 0x1A2BULL, 1000, 0.0, 33.25);
  b.displayed = false;
  b.dropped = true;
  b.screen_qpc = 0;
  b.ms_display_latency = kNaN;

  CaptureConfig c;
  const std::vector<FrameRecord> recs = {a, b};
  const std::string with_bom = vi::capture::write_frames_csv(recs, c);
  VI_REQUIRE(with_bom.size() > 3);
  VI_CHECK_EQ(with_bom.substr(0, 3), std::string("\xEF\xBB\xBF"));  // PresentMon writes a UTF-8 BOM
  const std::string plain = vi::capture::write_frames_csv(recs, c, true, false);
  VI_CHECK_EQ(with_bom.substr(3), plain);

  const Table t = read_back(with_bom);
  VI_CHECK(t.header == vi::capture::frame_csv_header(c, true));
  VI_REQUIRE(t.rows.size() == 2);
  VI_CHECK_EQ(cell(t, 0, "Application"), a.application);
  VI_CHECK_EQ(cell(t, 0, "ProcessID"), std::string("4242"));
  VI_CHECK_EQ(cell(t, 0, "SwapChainAddress"), std::string("0x1A2B"));  // console: 0x%llX
  VI_CHECK_EQ(cell(t, 0, "AllowsTearing"), std::string("1"));
  VI_CHECK_EQ(cell(t, 0, "SyncInterval"), std::string("-1"));
  VI_CHECK_EQ(cell(t, 0, "TimeInQPC"), std::to_string(UINT64_MAX - 1));  // integers are exact
  VI_CHECK_EQ(cell(t, 0, "MsAnimationError"), std::string("NA"));        // NaN is NA
  VI_CHECK_EQ(cell(t, 0, "MsBetweenPresents"), std::string("16.75"));
  VI_CHECK_EQ(cell(t, 0, "FrameId"), std::string("7"));
  VI_CHECK_EQ(cell(t, 1, "AllowsTearing"), std::string("0"));
  VI_CHECK_EQ(cell(t, 1, "Displayed"), std::string("0"));
  VI_CHECK_EQ(cell(t, 1, "Dropped"), std::string("1"));
  VI_CHECK_EQ(cell(t, 1, "MsDisplayLatency"), std::string("NA"));
  VI_CHECK_EQ(cell(t, 1, "MsBetweenAppStart"), std::string("0"));

  // No records: the header alone.
  const Table empty = read_back(vi::capture::write_frames_csv({}, c, false, false));
  VI_CHECK(empty.rows.empty());
  VI_CHECK(empty.header == vi::capture::frame_csv_header(c, false));
}

VI_TEST(window_helpers_are_half_open_and_skip_unusable_values) {
  std::vector<FrameRecord> recs;
  recs.push_back(app_frame(1, 1, 100, 10.0, 11.0));   // app cadence 10
  recs.push_back(app_frame(1, 1, 200, 0.0, 12.0));    // no MsBetweenAppStart: falls back to MsBetweenPresents
  recs.push_back(app_frame(1, 1, 300, kNaN, kNaN));   // nothing usable: skipped
  FrameRecord generated = app_frame(1, 1, 250, 5.0, 5.0);
  generated.is_app_frame = false;  // a generated / repeated display instance: never app cadence
  recs.push_back(generated);
  FrameRecord dropped = app_frame(1, 1, 400, 9.0, 9.0);
  dropped.displayed = false;
  dropped.screen_qpc = 0;
  recs.push_back(dropped);

  VI_CHECK((vi::capture::app_cadence_ms(recs, 0, UINT64_MAX) == std::vector<double>{10.0, 12.0, 9.0}));
  // [100, 200): the record AT the end is excluded, the one at the start included.
  VI_CHECK((vi::capture::app_cadence_ms(recs, 100, 200) == std::vector<double>{10.0}));
  VI_CHECK((vi::capture::app_cadence_ms(recs, 200, 401) == std::vector<double>{12.0, 9.0}));
  VI_CHECK(vi::capture::app_cadence_ms(recs, 150, 150).empty());

  // Display cadence: displayed records by screen QPC (start + 50 here); the dropped one never counts.
  VI_CHECK_EQ(vi::capture::display_cadence_ms(recs, 0, UINT64_MAX).size(), size_t{4});
  VI_CHECK_EQ(vi::capture::display_cadence_ms(recs, 150, 250).size(), size_t{1});  // screen 150 only
  VI_CHECK_EQ(vi::capture::display_cadence_ms(recs, 100, 150).size(), size_t{0});

  VI_CHECK_EQ(vi::capture::select_stream(recs, 1, 1).size(), recs.size());
  VI_CHECK(vi::capture::select_stream(recs, 1, 2).empty());
}

VI_TEST(summary_of_synthetic_streams) {
  std::vector<FrameRecord> recs;
  for (uint64_t i = 0; i < 30; ++i) recs.push_back(app_frame(7, 0xA0, 1000 + i * 10, 16.0, 16.0));
  recs[3].displayed = false;  // one of 30 application frames not displayed
  recs[3].screen_qpc = 0;
  FrameRecord fg = app_frame(7, 0xA0, 1005, 8.0, 8.0);
  fg.is_app_frame = false;
  fg.frame_type = "Intel XeSS-FG";
  recs.push_back(fg);
  for (uint64_t i = 0; i < 5; ++i) recs.push_back(app_frame(9, 0xB0, 1000 + i * 10, 33.0, 33.0));

  vi::capture::SummaryContext ctx;
  ctx.source = "etl";
  ctx.health.events_lost = 1;  // any loss makes the run invalid
  const auto s = vi::capture::summarize(recs, ctx);
  VI_CHECK_EQ(*s.find("source")->as_string(), std::string("etl"));
  VI_CHECK(s.find("window")->find("qpc_end")->is_null());  // UINT64_MAX = unbounded
  VI_CHECK(!*s.find("health")->find("valid")->as_bool());
  VI_CHECK_EQ(*s.find("presentmon_commit")->as_string(), std::string(vi::capture::presentmon_commit()));
  const auto* streams = s.find("streams")->as_array();
  VI_REQUIRE(streams != nullptr && streams->size() == 2);
  const auto& big = (*streams)[0];  // largest stream first
  VI_CHECK_EQ(*big.find("pid")->as_uint64(), uint64_t{7});
  VI_CHECK_EQ(*big.find("swap_chain")->as_string(), std::string("0xA0"));
  VI_CHECK_EQ(*big.find("records")->as_uint64(), uint64_t{31});
  VI_CHECK_EQ(*big.find("app_frames")->as_uint64(), uint64_t{30});
  VI_CHECK(std::fabs(*big.find("dropped_pct")->as_double() - 100.0 / 30.0) < 1e-9);
  VI_CHECK_EQ(*big.find("frame_types")->find("Application")->as_uint64(), uint64_t{30});
  VI_CHECK_EQ(*big.find("frame_types")->find("Intel XeSS-FG")->as_uint64(), uint64_t{1});
  VI_CHECK_EQ(*big.find("cpu_busy_ms_median")->as_double(), 4.0);
  VI_CHECK_EQ(*big.find("gpu_busy_ms_median")->as_double(), 8.0);
  VI_CHECK_EQ(*big.find("display_latency_ms")->find("count")->as_uint64(), uint64_t{29});
  // 30 samples: a 1% low averages 1 frame, far below the 20-frame minimum.
  VI_CHECK(!*big.find("app_cadence")->find("tail_sufficient_1pct")->as_bool());
  VI_CHECK_EQ(*(*streams)[1].find("pid")->as_uint64(), uint64_t{9});

  // A window restricts the per-stream figures to PresentStartTime in [qpc_begin, qpc_end).
  ctx.qpc_begin = 1000;
  ctx.qpc_end = 1020;
  const auto w = vi::capture::summarize(recs, ctx);
  VI_CHECK_EQ(*w.find("window")->find("qpc_end")->as_uint64(), uint64_t{1020});
  const auto& wbig = (*w.find("streams")->as_array())[0];
  VI_CHECK_EQ(*wbig.find("app_frames")->as_uint64(), uint64_t{2});  // starts 1000 and 1010
}

VI_TEST(drain_criterion) {
  using vi::capture::detail::drain_complete;
  using vi::capture::detail::StreamProgress;
  std::map<vi::capture::detail::StreamKey, StreamProgress> m;
  constexpr uint64_t kBoundary = 10'000;
  constexpr uint64_t kDeferral = 2'000;
  VI_CHECK(!drain_complete(m, kBoundary, kDeferral));  // nothing seen yet: wait for the deadline

  m[{1, 1}] = {kBoundary + 5, kBoundary};  // reported through the boundary
  VI_CHECK(drain_complete(m, kBoundary, kDeferral));

  m[{1, 2}] = {kBoundary - 100, kBoundary - 200};  // active in the deferral window, not reported through it
  VI_CHECK(!drain_complete(m, kBoundary, kDeferral));
  m[{1, 2}].last_emitted_start = kBoundary + 1;
  VI_CHECK(drain_complete(m, kBoundary, kDeferral));

  // Dequeued past the boundary but its record is still held back (look-ahead): not complete.
  m[{2, 1}] = {kBoundary + 50, kBoundary - 16};
  VI_CHECK(!drain_complete(m, kBoundary, kDeferral));
  m.erase({2, 1});

  // Idle stream: nothing dequeued in (boundary - deferral, boundary); exactly at the window edge is not idle.
  m[{3, 1}] = {kBoundary - kDeferral - 1, kBoundary - kDeferral - 20};
  VI_CHECK(drain_complete(m, kBoundary, kDeferral));
  m[{3, 1}] = {kBoundary - kDeferral, kBoundary - kDeferral - 20};
  VI_CHECK(!drain_complete(m, kBoundary, kDeferral));
  m.erase({3, 1});

  // No unsigned underflow when the boundary is smaller than the deferral window.
  std::map<vi::capture::detail::StreamKey, StreamProgress> early;
  early[{1, 1}] = {5, 0};
  VI_CHECK(!drain_complete(early, 10, kDeferral));
}

VI_TEST(start_validates_the_configuration_before_opening_anything) {
  // Every case names an ETL file that does not exist, so even a validation-order regression could never start a
  // real-time ETW session from this test.
  const std::filesystem::path missing = "vi_capture_test_no_such_file.etl";
  VI_REQUIRE(!std::filesystem::exists(missing));
  auto refused = [&](CaptureConfig c) {
    c.etl_in = missing;
    c.stop_stale_on_conflict = false;
    vi::capture::EtwPresentCapture cap;
    const auto r = cap.start(c);
    VI_CHECK(!cap.running());
    return r.has_value() ? 0u : r.error().code;
  };
  CaptureConfig c;
  c.ring_size = 3000;  // not a power of two
  VI_CHECK_EQ(refused(c), 87u);  // ERROR_INVALID_PARAMETER (winerror.h)
  c = {};
  c.deferral_s = kNaN;
  VI_CHECK_EQ(refused(c), 87u);
  c = {};
  c.deferral_s = -1.0;
  VI_CHECK_EQ(refused(c), 87u);
  c = {};
  c.poll_ms = 0;
  VI_CHECK_EQ(refused(c), 87u);
  c = {};
  VI_CHECK_EQ(refused(c), 2u);  // ERROR_FILE_NOT_FOUND: the ETL does not exist

  // Never started: stop() is a no-op, health is clean, nothing is running.
  vi::capture::EtwPresentCapture idle;
  idle.stop();
  VI_CHECK(!idle.running());
  VI_CHECK(idle.health().valid());
  VI_CHECK(idle.process_names().empty());
  VI_CHECK_EQ(vi::capture::presentmon_available(), !vi::capture::presentmon_commit().empty());
}
