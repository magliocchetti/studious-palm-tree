// End-to-end sweep of the stand-in renderer with in-process capture (no ETW, no privilege):
//   vi_tune sweep refrender --plan ofat --knob render_scale=0.5,1.0 --reps 2 --frames 300 --capture inproc
// The shipped manifest's "bench" mode opens an activated, monitor-sized window, so the test runs the same manifest with
// one added launch mode, "headless" (refrender --headless: no window, nothing takes the owner's focus). Checks: report.json
// has the 4 paired runs (+ the null-workload run), each valid or invalid with its recorded reasons; 2 blocks are marked
// "insufficient power"; the settings file is byte-identical afterwards; the undo journal is clean; `report` regenerates
// report.json byte-identically. Ctrl+C: once through Context::stop_requested, once as a real CTRL_C_EVENT on vi_tune's
// own hidden console.
#include <sstream>
#include <thread>

#include "cli.h"
#include "cli_test_util.h"
// After windows.h (cli_test_util.h): CreateToolhelp32Snapshot / PROCESSENTRY32W.
#include <tlhelp32.h>

#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/planner.h"
#include "vi/tune/report.h"

using namespace vi;
using namespace vi::tune::cli_test;

namespace {

// The shipped refrender manifest plus a "headless" launch mode, in the test's own games directory.
std::filesystem::path headless_games() {
  if (!std::filesystem::exists(std::filesystem::path(VI_TUNE_EXE).parent_path() / L"refrender.exe"))
    VI_SKIP("refrender.exe is not built (VI_BUILD_REFRENDER=OFF)");
  const auto games = fresh_dir("games");
  json::Value m = parse_json(read_text(std::filesystem::path(vi::to_wide(VI_TUNE_GAMES_DIR)) / "refrender.json"));
  json::Value headless = json::Value::object();
  headless["kind"] = "direct";
  headless["exe"] = "{BIN_DIR}/refrender.exe";
  json::Value args = json::Value::array();
  for (const char* a : {"--headless", "{frames}", "--warmup-frames", "{warmup_frames}", "--out", "{run_dir}"}) args.push(a);
  headless["args"] = std::move(args);
  headless["note"] = "test only: offscreen 320x200, no window";
  m["launch_modes"]["headless"] = std::move(headless);
  write_text(games / "refrender.json", tune::dump_canonical(m));
  return games;
}

std::filesystem::path fresh_settings() {
  const auto settings = fresh_dir("refrender") / "settings.json";
  write_text(settings, "{\n  \"schema_version\": 1,\n  \"render_scale\": 1.0\n}\n");
  return settings;
}

// A refrender.exe whose parent is `parent` (Toolhelp: no handle to it is opened).
bool renderer_child_running(DWORD parent) {
  vi::UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (!snap) return false;
  PROCESSENTRY32W e{};
  e.dwSize = sizeof e;
  for (BOOL ok = Process32FirstW(snap.get(), &e); ok; ok = Process32NextW(snap.get(), &e))
    if (e.th32ParentProcessID == parent && _wcsicmp(e.szExeFile, L"refrender.exe") == 0) return true;
  return false;
}

// Runs vi_tune.exe in its own hidden console (CREATE_NO_WINDOW: no window, the owner's focus is untouched), with Ctrl+C
// enabled as in an ordinary terminal. Once `started` exists and a renderer it launched is running, CTRL_C_EVENT goes to
// that console only: this process first leaves its own console and ignores the event. `started` must appear after the
// knobs_from schema run, which is a renderer child too. `signalled` reports whether the event was sent.
Result run_with_ctrl_c(const std::vector<std::string>& args, const std::filesystem::path& started, bool& signalled) {
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE out_r = nullptr, out_w = nullptr, err_r = nullptr, err_w = nullptr;
  if (!CreatePipe(&out_r, &out_w, &sa, 0) || !CreatePipe(&err_r, &err_w, &sa, 0)) throw std::runtime_error("CreatePipe failed");
  vi::UniqueHandle orh(out_r), ow(out_w), er(err_r), ew(err_w);
  SetHandleInformation(orh.get(), HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(er.get(), HANDLE_FLAG_INHERIT, 0);
  std::wstring cmd = quote(VI_TUNE_EXE);
  for (const std::string& a : args) cmd += L" " + quote(vi::to_wide(a));
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = ow.get();
  si.hStdError = ew.get();
  SetConsoleCtrlHandler(nullptr, FALSE);  // children inherit "Ctrl+C ignored" (the shell running ctest may set it)
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    throw std::runtime_error("cannot start vi_tune.exe");
  vi::UniqueHandle proc(pi.hProcess), thread(pi.hThread);
  ow.reset();
  ew.reset();
  Result r;
  auto drain = [](HANDLE h, std::string& sink) {
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof buf, &got, nullptr) && got) sink.append(buf, got);
  };
  std::thread t_out(drain, orh.get(), std::ref(r.out)), t_err(drain, er.get(), std::ref(r.err));
  bool running = false;
  for (int i = 0; i < 6000 && !running && WaitForSingleObject(proc.get(), 50) == WAIT_TIMEOUT; ++i)
    running = std::filesystem::exists(started) && renderer_child_running(pi.dwProcessId);
  signalled = false;
  if (running) {
    Sleep(300);  // past the renderer's start-up; it renders thousands of frames after that
    FreeConsole();
    if (AttachConsole(pi.dwProcessId)) {
      SetConsoleCtrlHandler(nullptr, TRUE);
      signalled = GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0) != FALSE;
      FreeConsole();
    }
  }
  const DWORD w = WaitForSingleObject(proc.get(), 600000);
  if (w != WAIT_OBJECT_0) TerminateProcess(proc.get(), 9);  // our own child only
  t_out.join();
  t_err.join();
  DWORD code = 0;
  GetExitCodeProcess(proc.get(), &code);
  r.exit_code = w == WAIT_OBJECT_0 ? static_cast<int>(code) : -1;
  return r;
}

}  // namespace

VI_TEST(sweep_inproc_refrender_headless) {
  const auto games = headless_games();
  const auto journal_dir = fresh_dir("journal");
  (void)fresh_dir("tune");
  const auto sweep_dir = data_dir() / "sweep";
  std::error_code ec;
  std::filesystem::remove_all(sweep_dir, ec);
  const auto settings = fresh_settings();
  const std::string sha_before = file_sha256(settings);

  const Result r = run_vi_tune({"--games-dir", vi::to_utf8(games.wstring()), "sweep", "refrender", "--plan", "ofat",
                                "--knob", "render_scale=0.5,1.0", "--reps", "2", "--frames", "300", "--warmup", "60",
                                "--capture", "inproc", "--launch-mode", "headless", "--cooldown", "0", "--seed", "7",
                                "--out", vi::to_utf8(sweep_dir.wstring()), "--json"});
  VI_REQUIRE(r.exit_code == 0 || r.exit_code == 8);  // 8 = every run invalid (e.g. no foreground window when headless)
  VI_CHECK(r.err.find("INSUFFICIENT POWER") != std::string::npos);

  const std::string report_text = read_text(sweep_dir / "report.json");
  const json::Value rep = parse_json(report_text);
  VI_CHECK(rep.find("schema")->as_int64() == std::optional<int64_t>(1));
  VI_CHECK(*rep.find("game")->as_string() == "refrender");
  VI_CHECK(rep.find("summary")->find("runs")->as_uint64() == std::optional<uint64_t>(4));
  size_t paired = 0, null_runs = 0;
  for (const json::Value& run : *rep.find("runs")->as_array()) {
    const std::string& phase = *run.find("phase")->as_string();
    if (phase == "null") {
      ++null_runs;
      continue;
    }
    ++paired;
    VI_CHECK(phase == "paired");
    VI_CHECK(*run.find("capture_source")->as_string() == "inproc");
    const bool valid = run.find("valid")->as_bool() == std::optional<bool>(true);
    const json::Array* failures = run.find("gates")->find("failures")->as_array();
    VI_REQUIRE(failures != nullptr);
    VI_CHECK(valid == failures->empty());
    for (const json::Value& f : *failures) VI_CHECK(!f.find("gate")->as_string()->empty() && !f.find("reason")->as_string()->empty());
    const json::Value summary = parse_json(read_text(sweep_dir / *run.find("run_dir")->as_string() / "summary.json"));
    VI_CHECK(summary.find("frames_measured")->as_uint64() == std::optional<uint64_t>(300));
    VI_CHECK(*summary.find("benchmark_window")->as_string() == "app_frame_id");  // the manifest's rule, echoed
  }
  VI_CHECK_EQ(paired, 4u);
  VI_CHECK_EQ(null_runs, 1u);
  VI_CHECK(*rep.find("power")->find("status")->as_string() == "insufficient power");  // 2 blocks: min p = 0.5
  VI_CHECK(read_text(sweep_dir / "report.md").find("INSUFFICIENT POWER") != std::string::npos);

  VI_CHECK(file_sha256(settings) == sha_before);  // restored byte-identical
  {
    UndoJournal j(journal_dir);
    VI_CHECK(!j.has_pending());
  }

  // Deterministic regeneration from the sweep journal.
  const Result again = run_vi_tune({"--games-dir", vi::to_utf8(games.wstring()), "report", vi::to_utf8(sweep_dir.wstring())});
  VI_CHECK_EQ(again.exit_code, 0);
  VI_CHECK(read_text(sweep_dir / "report.json") == report_text);

  // A finished sweep resumes as a no-op; a used directory is never overwritten by a new sweep.
  const std::vector<std::string> resume_cmd = {"--games-dir", vi::to_utf8(games.wstring()), "sweep", "refrender",
                                               "--resume", vi::to_utf8(sweep_dir.wstring())};
  const std::filesystem::path meta_path = sweep_dir / "vi_tune_sweep.json";
  const std::string meta_text = read_text(meta_path);
  const json::Value recorded = parse_json(meta_text);
  const json::Value* env_at_start = recorded.find("environment_at_start");  // written when the sweep started
  VI_REQUIRE(env_at_start != nullptr);
  VI_CHECK(env_at_start->find("umd_version")->as_string() != nullptr);
  VI_CHECK(env_at_start->find("refresh_hz")->as_uint64().has_value());
  VI_CHECK(env_at_start->find("hags_enabled") != nullptr);
  const Result resumed = run_vi_tune(resume_cmd);  // same environment: resumes
  VI_CHECK(resumed.exit_code == 0 || resumed.exit_code == 8);
  VI_CHECK(resumed.err.find("run 1 ") == std::string::npos);  // nothing re-ran
  VI_CHECK(resumed.err.find("no sweep-start environment") == std::string::npos);

  // A driver change while the sweep was stopped (simulated by editing the recorded start environment) refuses the
  // resume before anything is launched, naming the field.
  json::Value meta = parse_json(meta_text);
  meta["environment_at_start"]["umd_version"] = "0.0.0.0-test-driver";
  write_text(meta_path, tune::dump_canonical(meta));
  const Result changed = run_vi_tune(resume_cmd);
  VI_CHECK_EQ(changed.exit_code, 2);
  VI_CHECK(changed.err.find("cannot resume: graphics driver changed since sweep start (0.0.0.0-test-driver -> ") !=
           std::string::npos);
  VI_CHECK(changed.err.find("start a new sweep") != std::string::npos);
  VI_CHECK(changed.err.find("HAGS") == std::string::npos && changed.err.find("refresh rate") == std::string::npos);

  // A state file without the field (an older vi_tune) resumes as before, with a warning.
  json::Value old_meta = parse_json(meta_text);
  VI_REQUIRE(old_meta.mutable_object() != nullptr);
  std::erase_if(*old_meta.mutable_object(), [](const auto& kv) { return kv.first == "environment_at_start"; });
  write_text(meta_path, tune::dump_canonical(old_meta));
  const Result old_state = run_vi_tune(resume_cmd);
  VI_CHECK(old_state.exit_code == 0 || old_state.exit_code == 8);
  VI_CHECK(old_state.err.find("warning: vi_tune_sweep.json records no sweep-start environment") != std::string::npos);
  VI_CHECK(read_text(sweep_dir / "report.json") == report_text);
  write_text(meta_path, meta_text);
  const Result reuse = run_vi_tune({"--games-dir", vi::to_utf8(games.wstring()), "sweep", "refrender", "--knob",
                                    "render_scale=0.5,1.0", "--capture", "inproc", "--out", vi::to_utf8(sweep_dir.wstring())});
  VI_CHECK_EQ(reuse.exit_code, 2);
  VI_CHECK(file_sha256(settings) == sha_before);
}

// Ctrl+C: vi_tune.exe's console handler only raises Context::stop_requested. Raised here after the first run, the
// sweep must stop between runs with every change restored, and `--resume` must finish the remaining runs.
VI_TEST(sweep_stop_between_runs_then_resume) {
  const auto games = headless_games();
  const auto journal_dir = fresh_dir("journal");
  (void)fresh_dir("tune");
  const auto sweep_dir = data_dir() / "sweep_stop";
  std::error_code ec;
  std::filesystem::remove_all(sweep_dir, ec);
  const auto settings = fresh_settings();
  const std::string sha_before = file_sha256(settings);

  std::ostringstream out, err;
  std::istringstream no_input;
  vi::tune::cli::Context ctx;
  ctx.out = &out;
  ctx.err = &err;
  ctx.console = vi::tune::cli::stream_console(no_input, err);
  ctx.games_dir = games;
  ctx.bin_dir = std::filesystem::path(VI_TUNE_EXE).parent_path();
  int checks = 0;
  ctx.stop_requested = [&] { return ++checks > 1; };  // the owner presses Ctrl+C during the first run
  const int code = vi::tune::cli::run({"sweep", "refrender", "--plan", "ofat", "--knob", "render_scale=0.5,1.0", "--reps", "2",
                                       "--frames", "300", "--warmup", "60", "--capture", "inproc", "--launch-mode", "headless",
                                       "--cooldown", "0", "--seed", "11", "--out", vi::to_utf8(sweep_dir.wstring()), "--json"},
                                      ctx);
  VI_CHECK_EQ(code, 1);
  VI_CHECK(err.str().find("stopped by Ctrl+C after 1 run") != std::string::npos);
  VI_CHECK(parse_json(out.str()).find("stopped")->as_bool() == std::optional<bool>(true));
  VI_CHECK(file_sha256(settings) == sha_before);
  {
    UndoJournal j(journal_dir);
    VI_CHECK(!j.has_pending());
  }

  const Result resumed = run_vi_tune({"--games-dir", vi::to_utf8(games.wstring()), "sweep", "refrender", "--resume",
                                      vi::to_utf8(sweep_dir.wstring()), "--json"});
  VI_REQUIRE(resumed.exit_code == 0 || resumed.exit_code == 8);
  const json::Value done = parse_json(resumed.out);  // stdout stays pure JSON: the renderer's output goes to stderr
  VI_CHECK(done.find("complete")->as_bool() == std::optional<bool>(true));
  VI_CHECK(done.find("runs_executed")->as_uint64() == std::optional<uint64_t>(4));
  VI_CHECK(done.find("summary")->find("runs")->as_uint64() == std::optional<uint64_t>(4));
  VI_CHECK(file_sha256(settings) == sha_before);
}

// The real console path: Ctrl+C typed in vi_tune's console also reaches the renderer it launched (same console). The
// run in flight must still finish normally, then the sweep stops with everything restored. A renderer that received
// the Ctrl+C would die with STATUS_CONTROL_C_EXIT, and that broken run would be journaled, so --resume would never
// repeat it (vi_tune's main.cpp launches titles with Ctrl+C ignored).
VI_TEST(sweep_ctrl_c_in_the_console_finishes_the_run_in_flight) {
  const auto games = headless_games();
  const auto journal_dir = fresh_dir("journal");
  (void)fresh_dir("tune");
  const auto sweep_dir = data_dir() / "sweep_ctrl_c";
  std::error_code ec;
  std::filesystem::remove_all(sweep_dir, ec);
  const auto settings = fresh_settings();
  const std::string sha_before = file_sha256(settings);

  bool signalled = false;
  const Result r = run_with_ctrl_c({"--games-dir", vi::to_utf8(games.wstring()), "sweep", "refrender", "--plan", "ofat",
                                    "--knob", "render_scale=0.5,1.0", "--reps", "2", "--frames", "6000", "--warmup", "60",
                                    "--capture", "inproc", "--launch-mode", "headless", "--cooldown", "0", "--seed", "5",
                                    "--out", vi::to_utf8(sweep_dir.wstring()), "--json"},
                                   sweep_dir / std::string(tune::kSweepJournalName), signalled);
  VI_REQUIRE(signalled);
  VI_CHECK(r.err.find("stop requested") != std::string::npos);  // the signal reached vi_tune
  VI_CHECK_EQ(r.exit_code, 1);
  VI_CHECK(r.err.find("stopped by Ctrl+C") != std::string::npos);
  size_t runs = 0;
  std::istringstream journal(read_text(sweep_dir / std::string(tune::kSweepJournalName)));
  for (std::string line; std::getline(journal, line);) {
    const json::Value ev = parse_json(line);
    if (*ev.find("event")->as_string() != "run") continue;
    ++runs;
    const json::Value* result = ev.find("result");
    VI_CHECK(result->find("exit_code")->as_uint64() == std::optional<uint64_t>(0));  // not 0xC000013A
    VI_CHECK(result->find("frames_measured")->as_uint64() == std::optional<uint64_t>(6000));
  }
  VI_CHECK(runs >= 1);
  VI_CHECK(file_sha256(settings) == sha_before);
  UndoJournal j(journal_dir);
  VI_CHECK(!j.has_pending());
}

// A sweep refused before its plan was journaled (exit 6: a pending undo-journal entry) leaves only vi_tune_sweep.json;
// repeating the command is refused for that same reason again, never as "the directory already holds a sweep" (it
// would have nothing to resume). Nothing is launched: the refusal comes first.
VI_TEST(refused_sweep_leaves_its_directory_reusable) {
  const auto games = headless_games();
  const auto journal_dir = fresh_dir("journal");
  const auto sweep_dir = fresh_dir("sweep_refused");
  (void)fresh_settings();
  {
    UndoJournal j(journal_dir);
    VI_REQUIRE(j.record("test_only_kind", "sweep-reuse-test", json::Value::object(), json::Value::object()).has_value());
  }
  const std::vector<std::string> cmd = {"--games-dir", vi::to_utf8(games.wstring()), "sweep", "refrender", "--knob",
                                        "render_scale=0.5,1.0", "--reps", "2", "--capture", "inproc", "--launch-mode",
                                        "headless", "--out", vi::to_utf8(sweep_dir.wstring())};
  VI_CHECK_EQ(run_vi_tune(cmd).exit_code, 6);
  VI_CHECK(std::filesystem::exists(sweep_dir / "vi_tune_sweep.json"));
  VI_CHECK(!std::filesystem::exists(sweep_dir / std::string(tune::kSweepJournalName)));
  const Result again = run_vi_tune(cmd);
  VI_CHECK_EQ(again.exit_code, 6);
  VI_CHECK(again.err.find("already holds a sweep") == std::string::npos);
  (void)fresh_dir("journal");
}

// `vi_tune run` names the frame window of a fixed-work benchmark in its console summary (summary.json benchmark_window).
// With in-process capture the renderer's own measured frames are the window, and the manifest's rule (refrender:
// app_frame_id) is named as the one an ETW capture would use.
VI_TEST(run_prints_the_frame_window) {
  const auto games = headless_games();
  (void)fresh_dir("journal");
  (void)fresh_dir("tune");
  const auto run_dir = data_dir() / "run_window";
  std::error_code ec;
  std::filesystem::remove_all(run_dir, ec);
  const auto settings = fresh_settings();
  const std::string sha_before = file_sha256(settings);
  const Result r = run_vi_tune({"--games-dir", vi::to_utf8(games.wstring()), "run", "refrender", "--frames", "300",
                                "--warmup", "60", "--capture", "inproc", "--launch-mode", "headless", "--cooldown", "0",
                                "--out", vi::to_utf8(run_dir.wstring())});
  VI_REQUIRE(r.exit_code == 0 || r.exit_code == 8);  // 8: the run is invalid (no foreground window when headless)
  VI_CHECK(r.out.find("\nframe window: the title's in-process measured frames (benchmark.window app_frame_id applies "
                      "to ETW capture), 300 frame(s) measured") != std::string::npos);
  VI_CHECK(file_sha256(settings) == sha_before);
}
