// test_capture_gold_etl: offline replay of PresentMon's gold ETLs (Tests/Gold/test_case_0..5.etl) through
// vi_capture must reproduce the gold default-format CSVs (test_case_N.csv) written by the PresentMon v2.6.1
// console. The capture configuration is derived from each gold header exactly as the upstream harness derives
// the console's flags (Tests/PresentMon.cpp:230-279 in v2.6.1, default-format branch). Comparison is by column
// name with vi::csv: equal row counts in order, numbers within 1e-4 and within the gold's printed precision
// (cells_match), NA == NaN, strings exact. Only the gold columns our CSV maps are compared; any exclusion needs
// an entry with a reason in kExcluded (target: empty).
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "vi/capture/capture.h"
#include "vi/capture/frames.h"
#include "vi/core/csv.h"
#include "vi/core/fs.h"
#include "vi/core/test.h"

#ifndef VI_CAPTURE_TEST_HAVE_PM
#define VI_CAPTURE_TEST_HAVE_PM 0
#endif

using vi::capture::CaptureConfig;
using vi::capture::FrameRecord;

namespace {

// Gold columns deliberately not compared, with the reason. The target is an empty list.
struct Exclusion {
  const char* column;
  const char* reason;
};
constexpr Exclusion kExcluded[] = {{"", ""}};  // sentinel only: no exclusions

bool excluded(std::string_view column) {
  for (const auto& e : kExcluded) {
    if (*e.column && column == e.column) return true;
  }
  return false;
}

struct Table {
  std::vector<std::string> header;
  std::vector<std::vector<std::string>> rows;
};

Table parse_csv(std::string_view text, const char* what) {
  Table t;
  bool have_header = false;
  auto r = vi::csv::read(text, [&](const vi::csv::Row& row) {
    if (!have_header) {
      t.header = row.header.names();
      have_header = true;
    }
    t.rows.emplace_back(row.fields.begin(), row.fields.end());
    return true;
  });
  if (!r) {
    ::vi::test::report_failure(__FILE__, __LINE__, std::string(what) + ": csv: " + r.error().message);
    throw ::vi::test::Failure{};
  }
  if (!have_header) {
    auto h = vi::csv::read_header(text);
    if (h) t.header = h->names();
  }
  return t;
}

bool iequals(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
         });
}

// CheckAllIfAny of Tests/PresentMon.cpp: true when any column of the group is present; a partially present
// group makes the gold file unusable ("Missing required columns").
bool group(const std::vector<std::string>& header, std::initializer_list<const char*> columns) {
  size_t present = 0;
  for (const char* c : columns) {
    if (std::any_of(header.begin(), header.end(), [&](const std::string& h) { return iequals(h, c); })) ++present;
  }
  if (present != 0 && present != columns.size()) {
    ::vi::test::report_failure(__FILE__, __LINE__, std::string("gold header has a partial column group starting at ") +
                                                       *columns.begin());
  }
  return present != 0;
}

// The console flags Tests/PresentMon.cpp derives for a default-format gold CSV, as a CaptureConfig. Settings the
// harness leaves at the console defaults: every process captured (no --process_id), the 2048-entry circular
// buffer (PMTraceConsumer::PRESENTEVENT_CIRCULAR_BUFFER_SIZE), a 2 s deferral limit (MainThread.cpp) and no
// D3D12 PSO tracking (the console never sets mTrackD3D12ShaderCompilation).
CaptureConfig config_from_gold_header(const std::vector<std::string>& h, const std::filesystem::path& etl) {
  CaptureConfig c;
  c.etl_in = etl;
  c.all_processes = true;
  c.ring_size = 2048;
  c.deferral_s = 2.0;
  c.track_pso = false;
  c.track_display = group(h, {"AllowsTearing", "PresentMode", "MsBetweenDisplayChange", "MsUntilDisplayed",
                              "MsRenderPresentLatency", "MsAnimationError", "AnimationTime"});
  c.track_gpu = group(h, {"MsGPULatency", "MsGPUTime", "MsGPUBusy", "MsGPUWait"});
  c.track_gpu_video = group(h, {"MsVideoBusy"});
  c.track_input = group(h, {"MsClickToPhotonLatency", "MsAllInputToPhotonLatency"});
  c.track_frame_type = group(h, {"FrameType"});
  c.track_app_timing = group(h, {"MsInstrumentedLatency"});
  c.track_pc_latency = group(h, {"MsPCLatency"});
  return c;
}

bool parse_number(const std::string& s, double& out) {
  const char* b = s.data();
  const char* e = s.data() + s.size();
  auto r = std::from_chars(b, e, out);
  return r.ec == std::errc{} && r.ptr == e;
}

// Digits after the decimal point of a plain decimal literal ("-71.4189" -> 4, "357" -> 0).
int decimals_of(const std::string& s) {
  const auto dot = s.find('.');
  return dot == std::string::npos ? 0 : static_cast<int>(s.size() - dot - 1);
}

// NA == NaN (both files print missing values as NA), strings exact, numbers within the gold's printed precision.
// The console prints fixed decimals (%.4lf, or %.14lf for a few columns, PresentMon/CsvOutput.cpp) while our CSV
// keeps the full double, so ours must round to the gold text: |delta| <= half a unit in the gold's last printed
// place, plus 1e-9 of floating-point slack, and never more than the design's 1e-4 cap. The plain 1e-4 tolerance
// alone would hide an off-by-one-tick error: every gold ETL has a 10 MHz QPC, so one tick is exactly 1e-4 ms.
bool cells_match(const std::string& gold, const std::string& ours) {
  if (gold == ours) return true;
  double g = 0, o = 0;
  if (!parse_number(gold, g) || !parse_number(ours, o)) return false;
  const double tolerance = std::min(1e-4, 0.5 * std::pow(10.0, -decimals_of(gold)) + 1e-9);
  return std::fabs(g - o) <= tolerance;
}

std::filesystem::path gold_dir() {
#if VI_CAPTURE_TEST_HAVE_PM
  return std::filesystem::path(VI_PM_GOLD_DIR);
#else
  return {};
#endif
}

// Replays one gold ETL with the configuration derived from its gold header; returns the records.
std::vector<FrameRecord> replay(const Table& gold, const std::filesystem::path& etl, uint32_t poll_ms,
                                CaptureConfig* used = nullptr) {
  CaptureConfig cfg = config_from_gold_header(gold.header, etl);
  cfg.poll_ms = poll_ms;
  vi::capture::EtwPresentCapture capture;
  auto started = capture.start(cfg);
  if (!started) {
    ::vi::test::report_failure(__FILE__, __LINE__, "start: " + started.error().message);
    throw ::vi::test::Failure{};
  }
  VI_REQUIRE(capture.wait_until_finished(300000));
  capture.stop();
  std::vector<FrameRecord> records;
  capture.poll(records);
  VI_CHECK(!capture.running());
  VI_CHECK_EQ(capture.process_trace_status(), 0u);  // ERROR_SUCCESS: the whole ETL was processed
  const auto health = capture.health();
  VI_CHECK_EQ(health.overflowed_presents, uint64_t{0});
  VI_CHECK(health.valid());
  // Every application name the CSV reports came from a process event of the ETL (or is "<unknown>").
  const auto names = capture.process_names();
  for (const auto& rec : records) {
    if (rec.application == "<unknown>") continue;
    VI_CHECK(names.find(rec.process_id) != names.end());
  }
  if (used) *used = capture.config();
  return records;
}

struct Columns {
  std::vector<std::pair<size_t, size_t>> pairs;  // (gold column, our column)
  std::string names;
};

// Gold header intersected with ours; a gold column we do not produce must be on kExcluded.
Columns match_columns(const Table& gold, const Table& ours) {
  std::unordered_map<std::string, size_t> ours_index;
  for (size_t i = 0; i < ours.header.size(); ++i) ours_index.emplace(ours.header[i], i);
  Columns c;
  for (size_t g = 0; g < gold.header.size(); ++g) {
    const auto& name = gold.header[g];
    if (excluded(name)) continue;
    auto it = ours_index.find(name);
    if (it == ours_index.end()) {
      ::vi::test::report_failure(__FILE__, __LINE__, "gold column not produced by vi_capture: " + name);
      continue;
    }
    c.pairs.emplace_back(g, it->second);
    c.names += (c.names.empty() ? "" : ",") + name;
  }
  return c;
}

// Number of differing cells over the common rows; the first `report_limit` are reported as failures.
size_t count_mismatches(const Table& gold, const Table& ours, const Columns& cols, const std::string& label,
                        size_t report_limit) {
  const size_t n = std::min(ours.rows.size(), gold.rows.size());
  size_t mismatches = 0;
  for (size_t r = 0; r < n; ++r) {
    for (const auto& [gi, oi] : cols.pairs) {
      const std::string g = gi < gold.rows[r].size() ? gold.rows[r][gi] : std::string("<missing>");
      const std::string o = oi < ours.rows[r].size() ? ours.rows[r][oi] : std::string("<missing>");
      if (cells_match(g, o)) continue;
      if (mismatches++ < report_limit) {
        ::vi::test::report_failure(__FILE__, __LINE__,
                                   label + " row " + std::to_string(r + 1) + " column " + gold.header[gi] +
                                       ": gold=" + g + " ours=" + o);
      }
    }
  }
  return mismatches;
}

Table read_gold(int index) {
  auto text = vi::fs::read_file(gold_dir() / ("test_case_" + std::to_string(index) + ".csv"));
  VI_REQUIRE(text.has_value());
  Table t = parse_csv(*text, "gold");
  VI_REQUIRE(!t.header.empty());
  return t;
}

std::filesystem::path gold_etl(int index) { return gold_dir() / ("test_case_" + std::to_string(index) + ".etl"); }

// Kept for the tests below (cases run in registration order).
std::vector<FrameRecord> g_case0_records;
Table g_case0_gold;
Table g_case0_ours;
Columns g_case0_columns;

}  // namespace

VI_TEST(gold_etl_replay_matches_presentmon_console) {
  if constexpr (!VI_CAPTURE_TEST_HAVE_PM) VI_SKIP("third_party/GameTechDev__PresentMon not present (vendor_intake)");
  VI_REQUIRE(vi::capture::presentmon_available());
  std::printf("    PresentMon commit %s\n", std::string(vi::capture::presentmon_commit()).c_str());
  size_t total_rows = 0;
  for (int i = 0; i <= 5; ++i) {
    VI_REQUIRE(std::filesystem::is_regular_file(gold_etl(i)));
    const Table gold = read_gold(i);
    CaptureConfig used;
    const auto records = replay(gold, gold_etl(i), 100, &used);
    // Our CSV, read back with the same reader as the gold file.
    const Table ours = parse_csv(vi::capture::write_frames_csv(records, used), "ours");
    const Columns cols = match_columns(gold, ours);
    if (i == 0) std::printf("    compared columns (%zu): %s\n", cols.pairs.size(), cols.names.c_str());
    // PresentMon-compatible: without the vi_capture extras our header IS the console's header, in order.
    VI_CHECK(vi::capture::frame_csv_header(used, false) == gold.header);
    std::printf("    test_case_%d: gold rows=%zu ours=%zu\n", i, gold.rows.size(), ours.rows.size());
    VI_CHECK_EQ(ours.rows.size(), gold.rows.size());
    VI_CHECK(!cols.pairs.empty());
    const size_t bad = count_mismatches(gold, ours, cols, "test_case_" + std::to_string(i), 25);
    if (bad > 25) std::printf("    ... %zu mismatching cells in total\n", bad);
    total_rows += std::min(gold.rows.size(), ours.rows.size());
    if (i == 0) {
      g_case0_records = records;
      g_case0_gold = gold;
      g_case0_ours = ours;
      g_case0_columns = cols;
    }
  }
  std::printf("    %zu gold rows compared across 6 ETLs\n", total_rows);
  VI_CHECK(total_rows > 0);
}

// The comparison is not vacuous: shifted rows, a one-QPC-tick change (1e-4 ms at the gold ETLs' 10 MHz) in a
// 4-decimal column, a change in a 14-decimal column and NA-vs-number are detected; changes that still round to
// the gold text are not.
VI_TEST(gold_comparison_detects_differences) {
  if constexpr (!VI_CAPTURE_TEST_HAVE_PM) VI_SKIP("third_party/GameTechDev__PresentMon not present (vendor_intake)");
  VI_REQUIRE(!g_case0_ours.rows.empty() && !g_case0_columns.pairs.empty());
  const Columns& cols = g_case0_columns;
  VI_CHECK_EQ(count_mismatches(g_case0_gold, g_case0_ours, cols, "identity", 0), size_t{0});

  Table shifted = g_case0_ours;
  shifted.rows.erase(shifted.rows.begin());
  VI_CHECK(count_mismatches(g_case0_gold, shifted, cols, "shifted", 0) > 0);

  auto column = [](const Table& t, const char* name) {
    size_t col = SIZE_MAX;
    for (size_t i = 0; i < t.header.size(); ++i) {
      if (t.header[i] == name) col = i;
    }
    VI_REQUIRE(col != SIZE_MAX);
    return col;
  };
  // Our cell + d, written in shortest round-trip form (std::to_string would round to 6 decimals itself).
  auto shifted_cell = [](double v, double d) { return std::format("{}", v + d); };

  // MsCPUBusy: printed %.4lf by the console (always numeric: WriteMetricOrZero).
  const size_t busy = column(g_case0_ours, "MsCPUBusy");
  VI_REQUIRE(decimals_of(g_case0_gold.rows[0][column(g_case0_gold, "MsCPUBusy")]) == 4);
  double v = 0;
  VI_REQUIRE(parse_number(g_case0_ours.rows[0][busy], v));
  Table perturbed = g_case0_ours;
  perturbed.rows[0][busy] = shifted_cell(v, 1e-4);  // one QPC tick
  VI_CHECK_EQ(count_mismatches(g_case0_gold, perturbed, cols, "one tick", 0), size_t{1});
  perturbed.rows[0][busy] = shifted_cell(v, 4e-5);  // still rounds to the gold's 4 decimals
  VI_CHECK_EQ(count_mismatches(g_case0_gold, perturbed, cols, "rounds to gold", 0), size_t{0});
  perturbed.rows[0][busy] = "NA";
  VI_CHECK_EQ(count_mismatches(g_case0_gold, perturbed, cols, "NA", 0), size_t{1});

  // MsBetweenPresents: printed with 14 decimals (%.*lf, DBL_DIG - 1).
  const size_t between = column(g_case0_ours, "MsBetweenPresents");
  VI_REQUIRE(decimals_of(g_case0_gold.rows[0][column(g_case0_gold, "MsBetweenPresents")]) == 14);
  VI_REQUIRE(parse_number(g_case0_ours.rows[0][between], v));
  perturbed = g_case0_ours;
  perturbed.rows[0][between] = shifted_cell(v, 1e-6);
  VI_CHECK_EQ(count_mismatches(g_case0_gold, perturbed, cols, "14-decimal column", 0), size_t{1});
  perturbed.rows[0][between] = shifted_cell(v, 1e-12);  // floating-point noise
  VI_CHECK_EQ(count_mismatches(g_case0_gold, perturbed, cols, "noise", 0), size_t{0});
}

// The rows do not depend on how often the poll thread dequeues (batch boundaries): 1 ms and 250 ms polling
// give identical CSVs for the largest gold ETL. FrameId is the exception by construction: PresentData numbers
// frames with a process-wide counter (PresentMonTraceConsumer.cpp:27, gNextFrameId), so a second replay in the
// same process continues where the first stopped; it must differ by one constant offset.
VI_TEST(gold_replay_is_independent_of_poll_period) {
  if constexpr (!VI_CAPTURE_TEST_HAVE_PM) VI_SKIP("third_party/GameTechDev__PresentMon not present (vendor_intake)");
  const Table gold = read_gold(5);
  CaptureConfig used_fast, used_slow;
  const auto fast = replay(gold, gold_etl(5), 1, &used_fast);
  const auto slow = replay(gold, gold_etl(5), 250, &used_slow);
  VI_CHECK_EQ(fast.size(), gold.rows.size());
  VI_REQUIRE(slow.size() == fast.size());
  const Table a = parse_csv(vi::capture::write_frames_csv(fast, used_fast), "fast");
  const Table b = parse_csv(vi::capture::write_frames_csv(slow, used_slow), "slow");
  VI_REQUIRE(a.header == b.header);
  size_t differing = 0;
  bool have_offset = false;
  int64_t offset = 0;
  for (size_t r = 0; r < a.rows.size(); ++r) {
    VI_REQUIRE(a.rows[r].size() == a.header.size() && b.rows[r].size() == a.header.size());
    for (size_t c = 0; c < a.header.size(); ++c) {
      if (a.header[c] == "FrameId") {
        const int64_t d = std::stoll(b.rows[r][c]) - std::stoll(a.rows[r][c]);
        if (!have_offset) {
          offset = d;
          have_offset = true;
        }
        VI_CHECK_EQ(d, offset);
        continue;
      }
      if (a.rows[r][c] != b.rows[r][c] && differing++ < 10) {
        ::vi::test::report_failure(__FILE__, __LINE__,
                                   "poll 1 ms vs 250 ms: row " + std::to_string(r + 1) + " column " + a.header[c] +
                                       ": " + a.rows[r][c] + " vs " + b.rows[r][c]);
      }
    }
  }
  VI_CHECK_EQ(differing, size_t{0});
  VI_CHECK(have_offset && offset > 0);  // the second replay numbered its frames after the first one's
}

// PresentData keeps process-global state (the frame-id counter above), so one capture at a time per process.
VI_TEST(gold_one_capture_per_process) {
  if constexpr (!VI_CAPTURE_TEST_HAVE_PM) VI_SKIP("third_party/GameTechDev__PresentMon not present (vendor_intake)");
  const Table gold = read_gold(1);
  vi::capture::EtwPresentCapture first;
  VI_REQUIRE(first.start(config_from_gold_header(gold.header, gold_etl(1))).has_value());
  vi::capture::EtwPresentCapture second;
  const auto refused = second.start(config_from_gold_header(gold.header, gold_etl(1)));
  VI_REQUIRE(!refused.has_value());
  VI_CHECK_EQ(refused.error().code, 170u);  // ERROR_BUSY (winerror.h)
  VI_REQUIRE(first.wait_until_finished(300000));
  first.stop();
  std::vector<FrameRecord> records;
  first.poll(records);
  VI_CHECK_EQ(records.size(), gold.rows.size());
  // After stop() the next capture may start.
  vi::capture::EtwPresentCapture third;
  VI_CHECK(third.start(config_from_gold_header(gold.header, gold_etl(1))).has_value());
  third.stop();
  VI_CHECK(!third.running());
}

// Process filtering: a pid given to add_target_pid() BEFORE start() is the only process reported, and its rows
// are the gold rows of that process (the gold CSV captured every process).
VI_TEST(gold_pid_filter_with_pre_start_target) {
  if constexpr (!VI_CAPTURE_TEST_HAVE_PM) VI_SKIP("third_party/GameTechDev__PresentMon not present (vendor_intake)");
  const Table gold = read_gold(0);
  size_t pid_col = SIZE_MAX;
  for (size_t i = 0; i < gold.header.size(); ++i) {
    if (gold.header[i] == "ProcessID") pid_col = i;
  }
  VI_REQUIRE(pid_col != SIZE_MAX);
  // The non-DWM process with the most gold rows.
  std::unordered_map<std::string, size_t> rows_per_pid;
  std::unordered_map<std::string, std::string> app_of_pid;
  for (const auto& row : gold.rows) {
    ++rows_per_pid[row[pid_col]];
    app_of_pid[row[pid_col]] = row[0];
  }
  std::string target;
  for (const auto& [pid, n] : rows_per_pid) {
    if (iequals(app_of_pid[pid], "dwm.exe")) continue;
    if (target.empty() || n > rows_per_pid[target]) target = pid;
  }
  VI_REQUIRE(!target.empty());
  const auto target_pid = static_cast<uint32_t>(std::stoul(target));

  CaptureConfig cfg = config_from_gold_header(gold.header, gold_etl(0));
  cfg.all_processes = false;
  vi::capture::EtwPresentCapture capture;
  capture.add_target_pid(target_pid);  // before start(): merged into the configuration
  VI_REQUIRE(capture.start(cfg).has_value());
  VI_CHECK(capture.config().target_pids == std::vector<uint32_t>{target_pid});
  VI_REQUIRE(capture.wait_until_finished(300000));
  capture.stop();
  std::vector<FrameRecord> records;
  capture.poll(records);
  std::printf("    pid %u (%s): gold rows=%zu ours=%zu\n", target_pid, app_of_pid[target].c_str(), rows_per_pid[target],
              records.size());
  VI_CHECK(!records.empty());
  for (const auto& r : records) VI_CHECK_EQ(r.process_id, target_pid);
  VI_CHECK_EQ(records.size(), rows_per_pid[target]);
}

VI_TEST(gold_window_helpers_partition_the_run) {
  if constexpr (!VI_CAPTURE_TEST_HAVE_PM) VI_SKIP("third_party/GameTechDev__PresentMon not present (vendor_intake)");
  VI_REQUIRE(!g_case0_records.empty());
  const auto& recs = g_case0_records;
  // Full window: every application frame with a usable cadence value, every displayed record with a display
  // interval.
  const auto app_all = vi::capture::app_cadence_ms(recs, 0, UINT64_MAX);
  const auto disp_all = vi::capture::display_cadence_ms(recs, 0, UINT64_MAX);
  size_t app_expected = 0, disp_expected = 0;
  uint64_t lo = UINT64_MAX, hi = 0;
  for (const auto& r : recs) {
    const double v = (std::isfinite(r.ms_between_app_start) && r.ms_between_app_start > 0) ? r.ms_between_app_start
                                                                                           : r.ms_between_presents;
    if (r.is_app_frame && std::isfinite(v) && v > 0) ++app_expected;
    if (r.displayed && r.screen_qpc != 0 && std::isfinite(r.ms_between_display_change) &&
        r.ms_between_display_change > 0) {
      ++disp_expected;
    }
    lo = std::min(lo, r.present_start_qpc);
    hi = std::max(hi, r.present_start_qpc);
  }
  VI_CHECK(!app_all.empty());
  VI_CHECK(!disp_all.empty());
  VI_CHECK_EQ(app_all.size(), app_expected);
  VI_CHECK_EQ(disp_all.size(), disp_expected);
  // Half-open windows partition the run: [lo, mid) + [mid, hi + 1) == [lo, hi + 1).
  const uint64_t mid = lo + (hi - lo) / 2;
  const auto a1 = vi::capture::app_cadence_ms(recs, lo, mid);
  const auto a2 = vi::capture::app_cadence_ms(recs, mid, hi + 1);
  VI_CHECK_EQ(a1.size() + a2.size(), app_all.size());
  VI_CHECK(!a1.empty());
  VI_CHECK(!a2.empty());
  // An empty window selects nothing.
  VI_CHECK(vi::capture::app_cadence_ms(recs, mid, mid).empty());
  VI_CHECK(vi::capture::display_cadence_ms(recs, 0, 0).empty());

  // The summary covers every (pid, swap chain) stream and is serialisable.
  vi::capture::SummaryContext ctx;
  ctx.source = "etl";
  const auto summary = vi::capture::summarize(recs, ctx);
  const auto* streams = summary.find("streams");
  VI_REQUIRE(streams != nullptr && streams->as_array() != nullptr);
  VI_CHECK(!streams->as_array()->empty());
  VI_CHECK(!summary.dump(2).empty());
}
