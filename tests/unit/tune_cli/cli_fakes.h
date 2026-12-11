#pragma once
// Fakes for running vi::tune::cli::run in-process: nothing here launches a process, opens another process, starts
// ETW, samples telemetry or changes a power setting. Every launch attempt is counted so tests can prove none happened.
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "cli.h"
#include "cli_test_util.h"

namespace vi::tune::cli_test {

class FakeElevation final : public IElevationProbe {
 public:
  bool elevated = false;
  bool fail = false;
  std::expected<bool, std::string> is_elevated() override {
    if (fail) return std::unexpected(std::string("probe failed"));
    return elevated;
  }
};

class FakeClock final : public IClock {
 public:
  int64_t now = 1'000'000;
  int64_t qpc_now() override { return now += 10; }
  int64_t qpc_frequency() override { return 10'000'000; }
  void sleep_ms(uint32_t ms) override { now += static_cast<int64_t>(ms) * 10'000; }
  uint64_t unix_ms() override { return 1'765'000'000'000ull; }
};

// Counts every launch; schema requests answer with `schema` (a direct launch, so it must never happen elevated).
class FakeLauncher final : public IProcessLauncher {
 public:
  int direct = 0, uri = 0, schema_runs = 0, waits = 0;
  std::string schema;
  std::expected<LaunchedProcess, procctl::Error> launch_direct(const std::filesystem::path&, const std::wstring&,
                                                               const std::filesystem::path&, const procctl::KnobRequest&,
                                                               const procctl::LaunchPolicy&) override {
    ++direct;
    return std::unexpected(procctl::Error{procctl::Errc::refused, 0, "fake launcher never starts anything"});
  }
  std::expected<void, procctl::Error> launch_uri(const std::wstring&, const procctl::LaunchPolicy&) override {
    ++uri;
    return std::unexpected(procctl::Error{procctl::Errc::refused, 0, "fake launcher never starts anything"});
  }
  std::expected<LaunchedProcess, procctl::Error> wait_for_process(const std::vector<std::wstring>&, std::chrono::milliseconds,
                                                                  bool) override {
    ++waits;
    return std::unexpected(procctl::Error{procctl::Errc::timeout, 0, "fake"});
  }
  ExitWait wait_exit(const LaunchedProcess&, std::chrono::milliseconds) override { return ExitWait::Exited; }
  std::optional<uint32_t> exit_code(const LaunchedProcess&) override { return std::nullopt; }
  std::expected<uint32_t, procctl::Error> request_close(const LaunchedProcess&) override { return 0u; }
  void release(LaunchedProcess&) override {}
  std::expected<std::string, std::string> run_for_stdout(const std::filesystem::path&, const std::wstring&,
                                                         std::chrono::milliseconds) override {
    ++schema_runs;
    return schema;
  }
};

// A scripted process list: `before` until `started` is set, then `after` too; the foreground is `foreground`.
class FakeProcCtl final : public IProcCtl {
 public:
  std::vector<ProcessEntry> before, after;
  bool started = false;
  std::optional<uint32_t> foreground;
  std::map<uint32_t, ProcessDetails> detail;
  std::vector<ProcessEntry> snapshot() override {
    auto s = before;
    if (started) s.insert(s.end(), after.begin(), after.end());
    return s;
  }
  std::optional<uint32_t> foreground_pid() override { return started ? foreground : std::nullopt; }
  std::expected<ProcessDetails, procctl::Error> details(uint32_t pid) override {
    auto it = detail.find(pid);
    if (it == detail.end()) return std::unexpected(procctl::Error{procctl::Errc::not_found, 0, "fake"});
    return it->second;
  }
  procctl::KnobResult apply(const procctl::ProcessIdentity& id, const procctl::KnobRequest&, const procctl::ApplyPolicy&) override {
    procctl::KnobResult r;
    r.identity = id;
    r.error = {procctl::Errc::refused, 0, "fake"};
    return r;
  }
  std::expected<void, procctl::Error> restore(const procctl::KnobResult&, UndoJournal&) override { return {}; }
  procctl::ShapePlan shape_plan(const procctl::ProcessIdentity& t, const procctl::ShaperConfig&) override {
    procctl::ShapePlan p;
    p.target = t;
    return p;
  }
  std::vector<procctl::ShapeApplied> shape_apply(const procctl::ShapePlan&) override { return {}; }
  std::vector<procctl::ShapeRestored> shape_restore() override { return {}; }
  std::string power_describe(const procctl::PowerModeRequest&) override { return "fake power mode"; }
  std::expected<void, procctl::Error> power_apply(const procctl::PowerModeRequest&) override {
    return std::unexpected(procctl::Error{procctl::Errc::refused, 0, "fake"});
  }
  std::expected<void, procctl::Error> power_restore() override { return {}; }
};

class FakeCaptureFactory final : public ICaptureFactory {
 public:
  bool etw = false, inproc = true;
  CaptureAvailability availability(CaptureMode mode) override {
    CaptureAvailability a;
    a.available = (mode == CaptureMode::Etw && etw) || (mode == CaptureMode::Inproc && inproc);
    if (!a.available) a.reason = "fake: unavailable";
    return a;
  }
  std::unique_ptr<ICapture> create(CaptureMode) override { return nullptr; }
  uint32_t stop_stale_sessions() override { return 0; }
  std::string presentmon_commit() override { return "fake"; }
};

class FakeTelemetry final : public ITelemetry {
 public:
  std::expected<std::vector<telemetry::SourceInfo>, std::string> start() override { return std::unexpected(std::string("fake")); }
  void set_target_pid(std::optional<uint32_t>) override {}
  void stop() override {}
  telemetry::TelemetryLog log() const override { return {}; }
  telemetry::WindowSummary summarize(int64_t, int64_t) const override { return {}; }
  EnvironmentInfo environment() override {
    EnvironmentInfo e;
    e.refresh_hz = 60;
    e.ac_online = true;
    return e;
  }
  double measure_pkg_w(double) override { return std::numeric_limits<double>::quiet_NaN(); }
  void foreign_cpu_begin(const std::vector<uint32_t>&) override {}
  std::optional<double> foreign_cpu_end() override { return std::nullopt; }
};

// Answers questions from a script; confirmations run an optional hook (e.g. "the owner changes a setting") first.
class ScriptedConsole final : public cli::OwnerConsole {
 public:
  std::deque<std::string> answers;
  std::function<bool(std::string_view message)> on_confirm = [](std::string_view) { return true; };
  std::vector<std::string> transcript;
  bool confirm(std::string_view m) override {
    transcript.emplace_back(m);
    return on_confirm(m);
  }
  void info(std::string_view m) override { transcript.emplace_back(m); }
  std::optional<std::string> ask(std::string_view q) override {
    transcript.emplace_back(q);
    if (answers.empty()) return std::nullopt;
    std::string a = answers.front();
    answers.pop_front();
    return a;
  }
};

struct Harness {
  std::ostringstream out, err;
  std::shared_ptr<FakeElevation> elevation = std::make_shared<FakeElevation>();
  std::shared_ptr<FakeLauncher> launcher = std::make_shared<FakeLauncher>();
  std::shared_ptr<FakeProcCtl> procctl = std::make_shared<FakeProcCtl>();
  std::shared_ptr<FakeCaptureFactory> capture = std::make_shared<FakeCaptureFactory>();
  std::shared_ptr<ScriptedConsole> console = std::make_shared<ScriptedConsole>();
  cli::Context ctx;

  explicit Harness(const std::filesystem::path& games_dir) {
    ctx.out = &out;
    ctx.err = &err;
    ctx.console = console;
    ctx.games_dir = games_dir;
    ctx.bin_dir = data_dir() / "bin";
    cli::Backends& b = ctx.backends;
    b.clock = std::make_shared<FakeClock>();
    b.launcher = launcher;
    b.elevation = elevation;
    b.capture = capture;
    b.telemetry = std::make_shared<FakeTelemetry>();
    auto pc = procctl;
    b.procctl = [pc](UndoJournal&) -> std::shared_ptr<IProcCtl> { return pc; };
    b.calibration = [] { return CalibrationSample{}; };
    ctx.stop_requested = [] { return false; };
  }
  int run(std::vector<std::string> args) {
    out.str({});
    err.str({});
    return cli::run(args, ctx);
  }
};

}  // namespace vi::tune::cli_test
