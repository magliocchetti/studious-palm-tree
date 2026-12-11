// tune_e2e_etw (docs/PHASE1_DESIGN.md "a_validation" (4); LABELS integration privileged gpu; MUST-RUN W4 under OA-4):
//   vi_tune sweep refrender --plan ofat --knob shading_iterations=8,64 --reps 6 --frames 2400 --capture etw
// end to end, then:
//   * report.json is strict JSON, complete (one entry per planned run) and every run was captured over ETW;
//   * in each run (the null-workload run included) the ETW app-frame count of the measurement window equals the
//     renderer's in-process frame count, and the window holds exactly the in-process frames (vi_tune selects it by
//     provider frame id: config/games/refrender.json benchmark.window); matched by the Intel-PresentMon provider frame
//     id as in capture_oracle, every in-process frame was captured exactly once - only the renderer's post-roll frames
//     after the window may be missing (aval::window_complete); no run has a capture or process-exit gate failure;
//   * the settings file is restored byte-identical and the undo journal has nothing pending.
// The sweep runs with --cooldown 0 (no cooldown or idle baseline: nothing here measures performance). Its manifest is
// config/games/refrender.json with the renderer image switched to refrender_noactivate.exe (same CLI; its window never
// takes the focus), so every run fails the foreground gate by design and vi_tune exits 8 (all runs invalid) or 0.
// Exits 77 while real-time ETW is not permitted (OA-4), without the PresentMon subset or an interactive desktop, and
// when elevated (vi_tune never launches a title from an elevated token).
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "aval_util.h"
#include "vi/capture/capture.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/launch.h"
#include "vi/refrender/renderer.h"

namespace {

using vi::aval::at;
using vi::aval::fail;
using vi::json::Value;

constexpr uint32_t kReps = 6;
constexpr uint32_t kFrames = 2400;

// The renderer settings file the sweep edits (refrender schema v1): a light scene in a small window at vsync 1, so
// every present reaches the screen; shading_iterations is the swept knob and 8 its baseline.
constexpr std::string_view kSettingsFile = R"({
  "schema_version": 1,
  "output_mode": "windowed",
  "width": 640,
  "height": 360,
  "vsync": 1,
  "object_count": 2000,
  "particle_count": 20000,
  "shading_iterations": 8,
  "cpu_workers": 2,
  "cpu_sim_iterations": 200,
  "pm_markers": "on"
}
)";

void write_file(const std::filesystem::path& p, std::string_view bytes) {
  std::error_code ec;
  std::filesystem::create_directories(p.parent_path(), ec);
  if (auto w = vi::fs::atomic_write(p, bytes); !w)
    fail("cannot write " + vi::to_utf8(p.filename().wstring()) + ": " + w.error().message);
}

// config/games/refrender.json with every reference to the renderer image pointed at refrender_noactivate.exe.
void write_games_dir(const std::filesystem::path& games) {
  Value m = vi::aval::read_json(std::filesystem::path(VI_AVAL_GAMES_DIR) / L"refrender.json");
  const std::string exe = "{BIN_DIR}/refrender_noactivate.exe";
  vi::json::Array* discovery = m["install_discovery"].mutable_array();
  if (!discovery || discovery->size() != 1 || !discovery->front().find("value"))
    fail("refrender.json: unexpected install_discovery");
  discovery->front()["value"] = exe;
  Value names = Value::array();
  names.push("refrender_noactivate.exe");
  if (!at(m, {"process_match", "image_names"}).is_array()) fail("refrender.json: unexpected process_match");
  m["process_match"]["image_names"] = std::move(names);
  if (!at(m, {"launch_modes", "bench", "exe"}).is_string()) fail("refrender.json: unexpected launch_modes.bench");
  m["launch_modes"]["bench"]["exe"] = exe;
  write_file(games / L"refrender.json", m.dump(2) + "\n");
}

struct EtwAppFrame {
  uint32_t app_frame_id = 0;
  uint64_t present_start_qpc = 0;
};

// Application frames of a run's frames.csv (vi::capture::write_frames_csv, extended columns).
std::vector<EtwAppFrame> read_etw_app_frames(const std::filesystem::path& csv_path) {
  std::vector<EtwAppFrame> out;
  const auto n = vi::csv::read(vi::aval::read_text(csv_path), [&](const vi::csv::Row& r) {
    if (vi::aval::parse_number<uint32_t>(r, "IsAppFrame") == 1)
      out.push_back(
          {vi::aval::parse_number<uint32_t>(r, "AppFrameId"), vi::aval::parse_number<uint64_t>(r, "TimeInQPC")});
    return true;
  });
  if (!n) fail("frames.csv line " + std::to_string(n.error().line) + ": " + n.error().message);
  return out;
}

bool has_gate_failure(const Value& run, std::string_view gate) {
  const vi::json::Array* failures = at(run, {"gates", "failures"}).as_array();
  if (!failures) fail("report.json: gates.failures is not an array");
  return std::any_of(failures->begin(), failures->end(), [&](const Value& x) {
    const Value* g = x.find("gate");
    return g && g->as_string() && *g->as_string() == gate;
  });
}

void check_run(const std::filesystem::path& sweep, const Value& run) {
  const std::string* name = at(run, {"run_dir"}).as_string();
  if (!name) fail("report.json: run_dir is not a string");
  const std::filesystem::path dir = sweep / vi::to_wide(*name);
  std::printf("    %s %s %s: valid=%s gate failures=%s\n", name->c_str(), at(run, {"phase"}).dump(0).c_str(),
              at(run, {"config_id"}).dump(0).c_str(), at(run, {"valid"}).dump(0).c_str(),
              at(run, {"gates", "failures"}).dump(0).c_str());
  VI_CHECK(at(run, {"capture_source"}) == Value("etw"));
  VI_CHECK(!has_gate_failure(run, "capture"));
  VI_CHECK(!has_gate_failure(run, "process_exit"));

  const std::vector<vi::aval::InprocFrame> inproc = vi::aval::read_inproc_frames(dir / L"frames_inproc.csv");
  VI_REQUIRE(!inproc.empty());
  const uint32_t first = inproc.front().frame_id, last = inproc.back().frame_id;
  const std::vector<EtwAppFrame> etw = read_etw_app_frames(dir / L"frames.csv");
  const Value summary = vi::aval::read_json(dir / L"summary.json");  // the orchestrator's run summary

  // vi_tune's own count of its window (with ETW: min(app frames captured, --frames), src/tune/orchestrator.cpp).
  const auto measured = at(summary, {"frames_measured"}).as_uint64();
  VI_REQUIRE(measured.has_value());
  VI_CHECK_EQ(*measured, static_cast<uint64_t>(inproc.size()));

  // Every in-process frame was captured exactly once (provider frame id); after them come at most the renderer's
  // post-roll frames (refrender.exe's default: the manifest passes no --post-roll-frames).
  std::vector<uint32_t> ids;
  for (const EtwAppFrame& f : etw) ids.push_back(f.app_frame_id);
  const vi::aval::Coverage cov = vi::aval::coverage(first, inproc.size(), ids, vi::refrender::kDefaultPostRollFrames);
  VI_CHECK(cov.duplicated.empty());
  VI_CHECK_EQ(cov.outside, size_t{0});
  VI_CHECK(cov.missing.empty());
  VI_CHECK(vi::aval::window_complete(cov));

  // The count the spec names, recounted from frames.csv: ETW app frames in the window [qpc_begin, qpc_end) vs
  // in-process frames. And the window holds exactly the in-process frames: no warm-up frame, no measured frame left out.
  const auto qb = at(summary, {"window", "qpc_begin"}).as_uint64();
  const auto qe = at(summary, {"window", "qpc_end"}).as_uint64();
  VI_REQUIRE(qb && qe);
  std::vector<uint32_t> in_window;
  for (const EtwAppFrame& f : etw)
    if (f.present_start_qpc >= *qb && f.present_start_qpc < *qe) in_window.push_back(f.app_frame_id);
  std::sort(in_window.begin(), in_window.end());
  std::vector<uint32_t> foreign, left_out;
  for (uint32_t id : in_window)
    if (id < first || id > last) foreign.push_back(id);
  for (const vi::aval::InprocFrame& f : inproc)
    if (!std::binary_search(in_window.begin(), in_window.end(), f.frame_id)) left_out.push_back(f.frame_id);
  std::printf("      in-process %zu [%u..%u], ETW app %zu, window %zu: not in-process %s, left out %s, missing %s, "
              "post-roll captured %zu\n",
              inproc.size(), first, last, etw.size(), in_window.size(), vi::aval::id_list(foreign).c_str(),
              vi::aval::id_list(left_out).c_str(), vi::aval::id_list(cov.missing).c_str(), cov.post_roll);
  VI_CHECK_EQ(in_window.size(), inproc.size());
  VI_CHECK(foreign.empty());
  VI_CHECK(left_out.empty());
}

}  // namespace

VI_TEST(sweep_with_etw_capture) {
  const auto privilege = vi::capture::probe_capture_privilege();
  if (privilege.level == vi::capture::CapturePrivilege::None)
    VI_SKIP("real-time ETW not permitted (OA-4): " + privilege.owner_action);
  if (!vi::capture::presentmon_available()) VI_SKIP("built without the PresentMon subset");
  if (!vi::aval::interactive_desktop()) VI_SKIP("no interactive desktop for the renderer window");
  if (const auto elevated = vi::procctl::token_is_elevated(); !elevated || *elevated)
    VI_SKIP("elevated (or unknown) token: vi_tune never launches a title from it (exit 7)");

  const auto dir = vi::aval::fresh_data_dir(L"tune_e2e_etw");
  const auto settings = dir / L"refrender" / L"settings.json";
  write_file(settings, kSettingsFile);
  const std::string before = vi::aval::read_text(settings);
  write_games_dir(dir / L"games");
  const auto sweep = dir / L"sweep";

  const std::wstring args = L"--games-dir " + vi::aval::quoted(dir / L"games") +
                            L" sweep refrender --plan ofat --knob shading_iterations=8,64 --reps " +
                            std::to_wstring(kReps) + L" --frames " + std::to_wstring(kFrames) +
                            L" --capture etw --cooldown 0 --out " + vi::aval::quoted(sweep);
  vi::procctl::LaunchedProcess tune = vi::aval::launch(vi::aval::exe_dir() / L"vi_tune.exe", args);
  const auto code = vi::aval::wait_exit(tune, std::chrono::minutes(55));
  if (!code) fail("vi_tune sweep did not finish within 55 minutes");
  std::printf("    vi_tune exit code %u\n", *code);
  VI_REQUIRE(*code == 0 || *code == 8);  // 8: every run invalid (the foreground gate, see the header comment)

  const Value report = vi::aval::read_json(sweep / L"report.json");
  VI_CHECK(at(report, {"schema"}) == Value(1));
  VI_CHECK(at(report, {"game"}) == Value("refrender"));
  const vi::json::Array* planned = at(report, {"plan", "runs"}).as_array();
  const vi::json::Array* runs = at(report, {"runs"}).as_array();
  VI_REQUIRE(planned && runs);
  VI_CHECK_EQ(runs->size(), planned->size());
  VI_CHECK_EQ(runs->size(), size_t{2 * kReps + 1});  // the null-workload run, then both configurations per block
  for (const Value& run : *runs) check_run(sweep, run);

  VI_CHECK(vi::aval::read_text(settings) == before);
  vi::UndoJournal journal(vi::UndoJournal::default_dir());
  VI_CHECK(!journal.has_pending());
}
