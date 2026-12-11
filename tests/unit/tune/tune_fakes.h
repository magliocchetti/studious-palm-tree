#pragma once
// In-memory fakes for every vi_tune interface (tests never launch a game, touch a real settings file, change a process
// or the power mode, or start ETW). FakeWorld ties them together: a fake clock, a fake file system and a fake "game"
// that the fake launcher starts and the fake capture observes. Everything is deterministic: the same test produces the
// same bytes on every run.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "vi/core/csv.h"
#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/win.h"
#include "vi/refrender/renderer.h"  // kDefaultPostRollFrames only (header-only constant, nothing linked)
#include "vi/tune/adapter.h"
#include "vi/tune/inproc_frames.h"
#include "vi/tune/interfaces.h"
#include "vi/tune/manifest.h"

namespace vi::tune::fakes {

// The test's own data directory. ctest sets VI_DATA_DIR (vi_add_test ENVIRONMENT) into the build tree; a test
// run by hand without it must never fall back to the real per-user data directory, so this throws instead.
inline std::filesystem::path test_data_dir() {
  wchar_t buf[2] = {};
  if (GetEnvironmentVariableW(L"VI_DATA_DIR", buf, 2) == 0)
    throw std::runtime_error("VI_DATA_DIR is not set: run this test through ctest");
  return vi::fs::data_dir();
}

inline std::wstring norm(const std::filesystem::path& p) {
  std::wstring s = p.lexically_normal().generic_wstring();
  while (s.size() > 3 && s.back() == L'/') s.pop_back();
  for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
  return s;
}

class FakeFileSystem final : public IFileSystem {
 public:
  std::map<std::wstring, std::string> files;     // key: norm(path)
  std::map<std::wstring, std::filesystem::path> original;  // key -> path as written (for list_files)
  std::set<std::wstring> dirs;
  std::optional<std::wstring> onedrive_root;  // norm()
  std::function<bool(const std::filesystem::path&)> fail_write;
  uint64_t writes = 0;

  void put(const std::filesystem::path& p, std::string bytes) {
    files[norm(p)] = std::move(bytes);
    original[norm(p)] = p.lexically_normal();
  }
  std::expected<std::string, std::string> read(const std::filesystem::path& p) override {
    auto it = files.find(norm(p));
    if (it == files.end()) return std::unexpected(std::string("not found"));
    return it->second;
  }
  std::expected<void, std::string> write_atomic(const std::filesystem::path& p, std::string_view bytes) override {
    if (fail_write && fail_write(p)) return std::unexpected(std::string("injected write failure"));
    ++writes;
    put(p, std::string(bytes));
    return {};
  }
  std::expected<void, std::string> remove(const std::filesystem::path& p) override {
    files.erase(norm(p));
    original.erase(norm(p));
    return {};
  }
  bool exists(const std::filesystem::path& p) override { return files.contains(norm(p)); }
  std::expected<void, std::string> create_directories(const std::filesystem::path& p) override {
    dirs.insert(norm(p));
    return {};
  }
  std::expected<std::vector<FileEntry>, std::string> list_files(const std::filesystem::path& root, size_t max_depth,
                                                                size_t max_files) override {
    const std::wstring r = norm(root) + L"/";
    std::vector<FileEntry> out;
    for (const auto& [k, v] : files) {
      if (!k.starts_with(r)) continue;
      const size_t depth = static_cast<size_t>(std::count(k.begin() + static_cast<std::ptrdiff_t>(r.size()), k.end(), L'/'));
      if (depth > max_depth) continue;
      out.push_back({original[k], v.size()});
      if (out.size() >= max_files) break;
    }
    return out;
  }
  bool is_under_onedrive(const std::filesystem::path& p) override {
    return onedrive_root && norm(p).starts_with(*onedrive_root + L"/");
  }
};

class FakeClock final : public IClock {
 public:
  int64_t now = 1'000'000'000;  // 100 s into the fake QPC timeline
  int64_t freq = 10'000'000;    // 10 MHz, like this machine's QPC (any value works)
  int64_t qpc_now() override { return now; }
  int64_t qpc_frequency() override { return freq; }
  void sleep_ms(uint32_t ms) override { now += static_cast<int64_t>(ms) * freq / 1000; }
  uint64_t unix_ms() override { return 1'765'000'000'000ull + static_cast<uint64_t>(now / (freq / 1000)); }
  int64_t ms(double m) const { return static_cast<int64_t>(std::llround(m * static_cast<double>(freq) / 1000.0)); }
};

class FakeElevation final : public IElevationProbe {
 public:
  bool elevated = false;
  bool fail = false;
  std::expected<bool, std::string> is_elevated() override {
    if (fail) return std::unexpected(std::string("probe failed"));
    return elevated;
  }
};

class FakePrompt final : public IOwnerPrompt {
 public:
  bool answer = true;
  std::vector<std::string> messages;
  bool confirm(std::string_view m) override {
    messages.emplace_back(m);
    return answer;
  }
  void info(std::string_view m) override { messages.emplace_back(m); }
};

// ---- the fake game ------------------------------------------------------------------------------------------------
struct FakeRun {
  uint32_t pid = 0;
  int64_t launch_qpc = 0;
  int64_t exit_qpc = 0;
  uint32_t exit_code = 0;
  std::vector<capture::FrameRecord> etw_records;  // what an ETW capture would see
  std::filesystem::path run_dir;
  json::Value settings;  // the settings the game read at launch
  std::wstring args;
};

struct FakeWorld {
  std::shared_ptr<FakeFileSystem> fs = std::make_shared<FakeFileSystem>();
  std::shared_ptr<FakeClock> clock = std::make_shared<FakeClock>();
  std::filesystem::path data_dir = L"C:/fake/data";
  std::filesystem::path bin_dir = L"C:/fake/bin";
  std::filesystem::path documents = L"C:/fake/home/Documents";
  uint32_t next_pid = 4000;
  std::vector<FakeRun> runs;
  std::optional<FakeRun> current;
  // Settings-dependent frame time model of the fake stand-in (ms per app frame, before jitter).
  std::function<double(const json::Value& settings)> frame_ms = [](const json::Value& s) {
    auto num = [&](const char* k, double d) {
      const json::Value* v = s.find(k);
      return v && v->is_number() ? v->as_double().value_or(d) : d;
    };
    const double scale = num("render_scale", 1.0);
    return 4.0 + 8.0 * scale * scale + num("object_count", 20000) / 20000.0 + num("shading_iterations", 32) / 32.0;
  };
  // Hooks for crafted failures.
  std::function<void(FakeRun&)> on_game_exit;   // e.g. rewrite the settings file
  uint32_t exit_code = 0;
  bool write_inproc_csv = true;
  uint32_t inproc_rows_cap = UINT32_MAX;  // fewer measured rows than requested (frames_missing)
  std::set<uint32_t> etw_drop_ids;        // frames the fake ETW capture loses (crafted capture gaps)
  double vblank_ms = 1000.0 / 60.0;

  // Deterministic jitter in [-0.5, 0.5) from (run, frame) via a 64-bit mix (splitmix64 finaliser constants).
  static double jitter(uint64_t a, uint64_t b) {
    uint64_t z = a * 0x9E3779B97F4A7C15ull + b + 0x632BE59BD9B4E019ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return static_cast<double>(z >> 11) / 9007199254740992.0 - 0.5;
  }

  json::Value read_settings() {
    auto t = fs->read(data_dir / "refrender" / "settings.json");
    if (!t) return json::Value::object();
    json::ParseOptions po;
    po.allow_bom = true;
    auto v = json::parse(*t, po);
    return v ? std::move(*v) : json::Value::object();
  }

  // Starts the fake renderer: --bench-frames N --warmup-frames W [--post-roll-frames P] --out DIR. Writes
  // frames_inproc.csv (the in-process ground truth, measured frames only) and prepares the ETW view; the process "exits"
  // when the fake clock passes exit_qpc. Like refrender.exe it presents P unmeasured frames after the measured ones
  // (by default refrender's own kDefaultPostRollFrames) and tags frame f with provider frame id f; like a real capture
  // (vi/capture/capture.h stop()) the ETW view lacks the swap chain's first present (it seeds the metrics) and its
  // final displayed present.
  FakeRun start_game(const std::wstring& args) {
    FakeRun r;
    r.pid = next_pid++;
    r.launch_qpc = clock->now;
    r.args = args;
    r.exit_code = exit_code;
    r.settings = read_settings();
    uint32_t frames = 0, warmup = 0, post_roll = vi::refrender::kDefaultPostRollFrames;
    std::wstring out;
    {
      std::vector<std::wstring> tok;
      std::wstring cur;
      bool q = false;
      for (wchar_t c : args) {
        if (c == L'"') q = !q;
        else if (c == L' ' && !q) {
          if (!cur.empty()) tok.push_back(cur);
          cur.clear();
        } else cur.push_back(c);
      }
      if (!cur.empty()) tok.push_back(cur);
      for (size_t i = 0; i + 1 < tok.size(); ++i) {
        if (tok[i] == L"--bench-frames") frames = static_cast<uint32_t>(std::stoul(tok[i + 1]));
        if (tok[i] == L"--warmup-frames") warmup = static_cast<uint32_t>(std::stoul(tok[i + 1]));
        if (tok[i] == L"--post-roll-frames") post_roll = static_cast<uint32_t>(std::stoul(tok[i + 1]));
        if (tok[i] == L"--out") out = tok[i + 1];
      }
    }
    r.run_dir = out;
    const double base = frame_ms(r.settings);
    const uint64_t run_no = runs.size();
    int64_t t = r.launch_qpc + clock->ms(50);  // startup
    vi::csv::Writer w({"frame_id", "qpc_frame_start", "qpc_sim_begin", "qpc_sim_end", "qpc_submit_begin",
                       "qpc_submit_end", "qpc_present_begin", "qpc_present_end", "gpu_begin_qpc", "gpu_end_qpc",
                       "dxgi_present_count", "dxgi_present_refresh_count", "dxgi_sync_refresh_count", "dxgi_sync_qpc",
                       "dxgi_stats_hr", "last_present_count", "present_hr", "fg_frames_presented", "upscaler",
                       "pso_misses"});
    int64_t prev_start = 0;
    const uint32_t presented = warmup + frames + post_roll;
    for (uint32_t f = 0; f < presented; ++f) {
      const double ms = base * (1.0 + 0.2 * jitter(run_no, f));
      const int64_t start = t;
      const int64_t present = start + clock->ms(ms * 0.6);
      const int64_t present_end = present + clock->ms(0.2);
      const int64_t gpu_b = present - clock->ms(ms * 0.5);
      const int64_t gpu_e = gpu_b + clock->ms(ms * 0.9);
      if (f >= warmup && f - warmup < frames && f - warmup < inproc_rows_cap) {
        const uint32_t refresh = static_cast<uint32_t>(f) * 2;
        w.add(static_cast<uint64_t>(f)).add(start).add(start).add(start + clock->ms(0.5)).add(start + clock->ms(0.5));
        w.add(present).add(present).add(present_end).add(gpu_b).add(gpu_e);
        w.add(static_cast<uint64_t>(f)).add(static_cast<uint64_t>(refresh)).add(static_cast<uint64_t>(refresh));
        w.add(r.launch_qpc + static_cast<int64_t>(std::llround(refresh * vblank_ms * static_cast<double>(clock->freq) / 1000.0)));
        w.add("0x00000000").add(static_cast<uint64_t>(f)).add("0x00000000").add(static_cast<uint64_t>(1)).add("native");
        w.add(static_cast<uint64_t>(0));
        w.end_row();
      }
      capture::FrameRecord rec;
      rec.application = "refrender.exe";
      rec.process_id = r.pid;
      rec.swap_chain_address = 0x1000;
      rec.present_runtime = "DXGI";
      rec.frame_type = "Application";
      rec.is_app_frame = true;
      rec.displayed = true;
      rec.time_in_qpc = rec.present_start_qpc = static_cast<uint64_t>(present);
      rec.cpu_start_qpc = static_cast<uint64_t>(start);
      rec.ms_between_app_start = prev_start ? static_cast<double>(start - prev_start) * 1000.0 / static_cast<double>(clock->freq) : 0.0;
      rec.ms_between_presents = rec.ms_between_app_start;
      rec.ms_cpu_busy = ms * 0.6;
      rec.ms_cpu_wait = 0.2;
      rec.ms_gpu_busy = ms * 0.9;
      rec.screen_qpc = static_cast<uint64_t>(present_end + clock->ms(vblank_ms));
      rec.ms_between_display_change = rec.ms_between_app_start;
      rec.ms_display_latency = ms * 0.6 + vblank_ms;
      rec.app_frame_id = f;
      if (f != 0 && f + 1 != presented && !etw_drop_ids.contains(f)) r.etw_records.push_back(rec);
      prev_start = start;
      t = start + clock->ms(ms);
    }
    r.exit_qpc = t + clock->ms(30);
    if (write_inproc_csv && !out.empty()) fs->put(std::filesystem::path(out) / std::string(kInprocFramesFile), w.str());
    current = r;
    return r;
  }

  bool running() const { return current && clock->now < current->exit_qpc; }
  void finish_current() {
    if (!current) return;
    if (on_game_exit) on_game_exit(*current);
    runs.push_back(*current);
    current.reset();
  }

  PathContext paths() const {
    PathContext ctx;
    ctx.data_dir = data_dir;
    ctx.bin_dir = bin_dir;
    ctx.documents = documents;
    ctx.local_app_data = std::filesystem::path(L"C:/fake/home/AppData/Local");
    return ctx;
  }
};

class FakeLauncher final : public IProcessLauncher {
 public:
  explicit FakeLauncher(FakeWorld& w) : w_(w) {}
  std::string schema_json;  // what run_for_stdout returns (refrender --dump-settings-schema)
  std::vector<std::wstring> launches;
  std::vector<std::wstring> uris;
  bool refuse_elevated_in_policy = true;

  std::expected<LaunchedProcess, procctl::Error> launch_direct(const std::filesystem::path& exe, const std::wstring& args,
                                                               const std::filesystem::path&,
                                                               const procctl::KnobRequest& pre,
                                                               const procctl::LaunchPolicy& policy) override {
    if (policy.kernel_anti_cheat) return std::unexpected(procctl::Error{procctl::Errc::refused, 0, "kernel anti-cheat"});
    if (refuse_elevated_in_policy && policy.elevation_probe) {
      auto e = policy.elevation_probe();
      if (!e || *e) return std::unexpected(procctl::Error{procctl::Errc::refused, 0, "elevated"});
    }
    launches.push_back(exe.filename().wstring() + L" " + args);
    const FakeRun r = w_.start_game(args);
    LaunchedProcess p;
    p.identity.pid = r.pid;
    p.identity.image_name = exe.filename().wstring();
    p.identity.create_time = static_cast<uint64_t>(r.launch_qpc);
    p.token = r.pid;
    if (!pre.empty()) {
      p.pre_resume_knobs.identity = p.identity;
      p.pre_resume_knobs.tier_used = procctl::Tier::T3_SetInformation;
      if (pre.priority) {
        procctl::KnobOutcome k;
        k.knob = "priority";
        k.requested = procctl::to_string(*pre.priority);
        k.achieved = knob_fail ? json::Value("normal") : k.requested.clone();
        k.attempted = true;
        k.ok = !knob_fail;
        p.pre_resume_knobs.knobs.push_back(k);
      }
    }
    return p;
  }
  bool knob_fail = false;
  std::expected<void, procctl::Error> launch_uri(const std::wstring& uri, const procctl::LaunchPolicy& policy) override {
    if (policy.elevation_probe) {
      auto e = policy.elevation_probe();
      if (!e || *e) return std::unexpected(procctl::Error{procctl::Errc::refused, 0, "elevated"});
    }
    uris.push_back(uri);
    return {};
  }
  std::expected<LaunchedProcess, procctl::Error> wait_for_process(const std::vector<std::wstring>& names,
                                                                  std::chrono::milliseconds, bool anti_cheat) override {
    // A "manual" / URI launch: the game appears 2 s later and runs a long session.
    w_.clock->sleep_ms(2000);
    const FakeRun r = w_.start_game(L"");
    w_.current->exit_qpc = w_.clock->now + w_.clock->ms(3'600'000);
    LaunchedProcess p;
    p.identity.pid = r.pid;
    p.identity.image_name = names.empty() ? L"game.exe" : names.front();
    p.identity.create_time = static_cast<uint64_t>(r.launch_qpc);
    p.anti_cheat = anti_cheat;
    return p;
  }
  ExitWait wait_exit(const LaunchedProcess& p, std::chrono::milliseconds timeout) override {
    if (!w_.current || w_.current->pid != p.identity.pid) return ExitWait::Exited;
    const int64_t until = w_.clock->now + w_.clock->ms(static_cast<double>(timeout.count()));
    if (until >= w_.current->exit_qpc) {
      w_.clock->now = std::max(w_.clock->now, w_.current->exit_qpc);
      last_exit_code_ = w_.current->exit_code;
      w_.finish_current();
      return ExitWait::Exited;
    }
    w_.clock->now = until;
    return ExitWait::TimedOut;
  }
  std::optional<uint32_t> exit_code(const LaunchedProcess& p) override {
    if (!p.token) return std::nullopt;
    if (w_.current && w_.current->pid == p.identity.pid) return std::nullopt;
    return last_exit_code_;
  }
  std::expected<uint32_t, procctl::Error> request_close(const LaunchedProcess& p) override {
    if (w_.current && w_.current->pid == p.identity.pid) w_.current->exit_qpc = w_.clock->now + w_.clock->ms(500);
    return 1u;
  }
  void release(LaunchedProcess& p) override {
    if (w_.current && w_.current->pid == p.identity.pid) w_.finish_current();
    p.token = 0;
  }
  std::expected<std::string, std::string> run_for_stdout(const std::filesystem::path&, const std::wstring&,
                                                         std::chrono::milliseconds) override {
    if (schema_json.empty()) return std::unexpected(std::string("no schema"));
    return schema_json;
  }

 private:
  FakeWorld& w_;
  uint32_t last_exit_code_ = 0;
};

class FakeProcCtl final : public IProcCtl {
 public:
  explicit FakeProcCtl(FakeWorld& w) : w_(w) {}
  std::vector<ProcessEntry> extra;   // other processes "running"
  bool foreground_is_game = true;
  std::optional<uint32_t> foreground_override;  // when set, the foreground window belongs to this pid
  uint32_t applies = 0, restores = 0, shape_applies = 0, shape_restores = 0, power_applies = 0, power_restores = 0;
  bool apply_fail = false;

  std::vector<ProcessEntry> snapshot() override {
    std::vector<ProcessEntry> s = extra;
    if (w_.current && w_.running()) s.push_back({w_.current->pid, 1, L"refrender.exe"});
    return s;
  }
  std::optional<uint32_t> foreground_pid() override {
    if (foreground_override) return foreground_override;
    if (foreground_is_game && w_.current) return w_.current->pid;
    return 99;
  }
  std::expected<ProcessDetails, procctl::Error> details(uint32_t pid) override {
    ProcessDetails d;
    d.identity.pid = pid;
    for (const ProcessEntry& e : extra)
      if (e.pid == pid) d.identity.image_name = e.image_name;
    d.file_version = "1.0.0.0";
    return d;
  }
  procctl::KnobResult apply(const procctl::ProcessIdentity& id, const procctl::KnobRequest& req,
                            const procctl::ApplyPolicy& policy) override {
    ++applies;
    procctl::KnobResult r;
    r.identity = id;
    r.tier_used = policy.max_tier;
    if (req.priority) {
      procctl::KnobOutcome k;
      k.knob = "priority";
      k.requested = procctl::to_string(*req.priority);
      k.achieved = apply_fail ? json::Value("normal") : k.requested.clone();
      k.attempted = true;
      k.ok = !apply_fail;
      r.knobs.push_back(k);
    }
    return r;
  }
  std::expected<void, procctl::Error> restore(const procctl::KnobResult&, UndoJournal&) override {
    ++restores;
    return {};
  }
  procctl::ShapePlan shape_plan(const procctl::ProcessIdentity& target, const procctl::ShaperConfig&) override {
    procctl::ShapePlan p;
    p.target = target;
    return p;
  }
  std::vector<procctl::ShapeApplied> shape_apply(const procctl::ShapePlan&) override {
    ++shape_applies;
    return {};
  }
  std::vector<procctl::ShapeRestored> shape_restore() override {
    ++shape_restores;
    return {};
  }
  std::string power_describe(const procctl::PowerModeRequest&) override { return "power mode (AC): fake -> fake"; }
  std::function<void()> on_power_apply;  // test probe: runs at the moment of the change
  std::expected<void, procctl::Error> power_apply(const procctl::PowerModeRequest&) override {
    if (on_power_apply) on_power_apply();
    ++power_applies;
    return {};
  }
  std::expected<void, procctl::Error> power_restore() override {
    ++power_restores;
    return {};
  }

 private:
  FakeWorld& w_;
};

class FakeCapture final : public ICapture {
 public:
  FakeCapture(FakeWorld& w, CaptureMode m, capture::Health h) : w_(w), mode_(m), health_(h) {}
  CaptureMode mode() const override { return mode_; }
  std::expected<void, std::string> start(const std::vector<uint32_t>& pids) override {
    pids_ = pids;
    return {};
  }
  void add_target_pid(uint32_t pid) override { pids_.push_back(pid); }
  void stop(std::optional<int64_t>) override {}
  std::expected<CollectedFrames, std::string> collect(const std::filesystem::path& run_dir) override {
    CollectedFrames out;
    if (mode_ == CaptureMode::Inproc) {
      auto t = w_.fs->read(run_dir / std::string(kInprocFramesFile));
      if (!t) return std::unexpected(std::string("frames_inproc.csv missing"));
      auto f = parse_inproc_frames(*t, w_.clock->freq, pids_.empty() ? 0 : pids_.front());
      if (!f) return std::unexpected(f.error());
      out.records = std::move(f->records);
      out.vblank_ms = f->vblank_ms;
      out.inproc_rows = f->rows;
      return out;
    }
    for (const FakeRun& r : w_.runs)
      if (std::find(pids_.begin(), pids_.end(), r.pid) != pids_.end())
        out.records.insert(out.records.end(), r.etw_records.begin(), r.etw_records.end());
    return out;
  }
  capture::Health health() const override { return health_; }

 private:
  FakeWorld& w_;
  CaptureMode mode_;
  capture::Health health_;
  std::vector<uint32_t> pids_;
};

class FakeCaptureFactory final : public ICaptureFactory {
 public:
  explicit FakeCaptureFactory(FakeWorld& w) : w_(w) {}
  bool etw_available = false;
  capture::Health health;
  CaptureAvailability availability(CaptureMode m) override {
    CaptureAvailability a;
    a.available = m == CaptureMode::Inproc || (m == CaptureMode::Etw && etw_available);
    if (!a.available) {
      a.reason = "fake: no Performance Log Users membership";
      a.owner_action = "fake owner action";
    }
    return a;
  }
  std::unique_ptr<ICapture> create(CaptureMode m) override { return std::make_unique<FakeCapture>(w_, m, health); }
  uint32_t stop_stale_sessions() override { return 0; }
  std::string presentmon_commit() override { return "fake-presentmon"; }

 private:
  FakeWorld& w_;
};

class FakeTelemetry final : public ITelemetry {
 public:
  explicit FakeTelemetry(FakeWorld& w) : w_(w) {}
  EnvironmentInfo env = [] {
    EnvironmentInfo e;
    e.hags_enabled = true;
    e.umd_version = "1.2.3.4";
    e.refresh_hz = 60;
    e.ac_online = true;
    e.power_mode = "balanced";
    e.os_build = "10.0.1.0";
    e.fingerprint = json::Value::object();
    return e;
  }();
  std::optional<EnvironmentInfo> env_after;  // returned after the first call (crafted environment change)
  std::vector<telemetry::PowerEvent> events;  // put into the log
  double pkg_w = 12.0;
  std::vector<double> pkg_sequence;  // measure_pkg_w answers (then idle_w)
  double idle_w = 5.0;
  bool start_fail = false;
  uint32_t starts = 0, measure_calls = 0;
  double foreign_s = 1.0;

  std::expected<std::vector<telemetry::SourceInfo>, std::string> start() override {
    if (start_fail) return std::unexpected(std::string("fake sampler failure"));
    ++starts;
    running_ = true;
    begin_ = w_.clock->now;
    return std::vector<telemetry::SourceInfo>{};
  }
  void set_target_pid(std::optional<uint32_t>) override {}
  void stop() override {
    running_ = false;
    end_ = w_.clock->now;
  }
  telemetry::TelemetryLog log() const override {
    telemetry::TelemetryLog l;
    l.qpc_freq = w_.clock->freq;
    l.power_events = events;
    return l;
  }
  telemetry::WindowSummary summarize(int64_t b, int64_t e) const override {
    telemetry::WindowSummary s;
    s.qpc_begin = b;
    s.qpc_end = e;
    s.seconds = static_cast<double>(e - b) / static_cast<double>(w_.clock->freq);
    s.pkg.energy_j = pkg_w * s.seconds;
    s.pkg.avg_w = pkg_w;
    s.pkg.p95_w = pkg_w;
    s.ac_online = true;
    s.valid = b >= begin_ && e <= end_;
    if (!s.valid) s.invalid_reasons.push_back("fake: window outside the sampler's lifetime");
    return s;
  }
  EnvironmentInfo environment() override {
    ++env_calls_;
    if (env_after && env_calls_ > 1) return *env_after;
    return env;
  }
  double measure_pkg_w(double seconds) override {
    ++measure_calls;
    w_.clock->sleep_ms(static_cast<uint32_t>(seconds * 1000));
    if (!pkg_sequence.empty()) {
      const double v = pkg_sequence.front();
      pkg_sequence.erase(pkg_sequence.begin());
      return v;
    }
    return idle_w;
  }
  void foreign_cpu_begin(const std::vector<uint32_t>&) override {}
  std::optional<double> foreign_cpu_end() override { return foreign_s; }

 private:
  FakeWorld& w_;
  bool running_ = false;
  int64_t begin_ = 0, end_ = 0;
  uint32_t env_calls_ = 0;
};

// Everything wired together.
struct Rig {
  FakeWorld world;
  std::shared_ptr<FakeLauncher> launcher = std::make_shared<FakeLauncher>(world);
  std::shared_ptr<FakeProcCtl> procctl = std::make_shared<FakeProcCtl>(world);
  std::shared_ptr<FakeCaptureFactory> capture = std::make_shared<FakeCaptureFactory>(world);
  std::shared_ptr<FakeTelemetry> telemetry = std::make_shared<FakeTelemetry>(world);
  std::shared_ptr<FakeElevation> elevation = std::make_shared<FakeElevation>();
  std::shared_ptr<FakePrompt> prompt = std::make_shared<FakePrompt>();
  uint32_t calibrations = 0;

  Services services(UndoJournal& journal) {
    Services s;
    s.fs = world.fs;
    s.clock = world.clock;
    s.launcher = launcher;
    s.elevation = elevation;
    s.capture = capture;
    s.telemetry = telemetry;
    s.procctl = procctl;
    s.prompt = prompt;
    s.journal = &journal;
    s.paths = world.paths();
    s.backup_dir = world.data_dir / "tune" / "backups";
    s.calibration = [this] {
      CalibrationSample c;
      c.qpc_begin = world.clock->now;
      world.clock->sleep_ms(200);
      c.qpc_end = world.clock->now;
      c.ns = 2.0e8 + 1.0e6 * static_cast<double>(calibrations++ % 3);
      c.verified = true;
      return c;
    };
    return s;
  }
};

// The schema refrender prints with --dump-settings-schema (the subset these tests use; contract in
// docs/PHASE1_DESIGN.md refrender_core).
inline const char* kRefrenderSchema = R"({
  "schema_version": 1,
  "tool": "refrender",
  "keys": [
    {"name": "render_scale", "type": "number", "range": [0.25, 1.0], "default": 1.0, "feature_backed": false, "json_pointer": "/render_scale"},
    {"name": "vsync", "type": "integer", "range": [0, 1], "default": 1, "feature_backed": false},
    {"name": "object_count", "type": "integer", "range": [1, 200000], "default": 20000, "feature_backed": false},
    {"name": "shading_iterations", "type": "integer", "range": [0, 512], "default": 32, "feature_backed": false},
    {"name": "pso_cache", "type": "enum", "enum": ["on", "off", "cold"], "default": "on", "feature_backed": false},
    {"name": "upscaler", "type": "enum", "default": "native", "feature_backed": true, "enum": ["native", "xess"],
     "values": [{"name": "native", "available": true, "reason": ""}, {"name": "xess", "available": false, "reason": "XeSS SDK not found"}]},
    {"name": "frame_gen", "type": "enum", "default": "off", "feature_backed": true, "enum": ["off"],
     "values": [{"name": "off", "available": true, "reason": ""}]}
  ]
})";

#ifdef VI_TUNE_SOURCE_DIR
// A shipped manifest ALONE: config/games/<id>.json is read (read-only) from the repository and loaded through an
// in-memory games directory, so a git-ignored learn-mode overlay (<id>.local.json) on the developer's machine can never
// change what a test sees.
inline std::expected<GameManifest, TuneError> load_shipped_manifest(std::string_view id) {
  const std::string file = std::string(id) + ".json";
  auto text = vi::fs::read_file(std::filesystem::path(VI_TUNE_SOURCE_DIR) / "config" / "games" / file);
  if (!text) return std::unexpected(make_error(ExitCode::manifest_invalid, "cannot read the shipped " + file));
  FakeFileSystem fs;
  const std::filesystem::path games = L"C:/shipped/games";
  fs.put(games / file, std::move(*text));
  return load_manifest(fs, games, id);
}

// The shipped config/games/refrender.json with the knobs of kRefrenderSchema applied (knobs_from).
inline GameManifest load_refrender_for_tests() {
  auto m = load_shipped_manifest("refrender");
  if (!m) throw std::runtime_error("refrender.json: " + to_string(m.error()));
  json::ParseOptions po;
  auto schema = json::parse(kRefrenderSchema, po);
  if (!schema || !apply_cli_schema(*m, *schema)) throw std::runtime_error("test schema does not apply");
  return std::move(*m);
}
#endif

}  // namespace vi::tune::fakes
