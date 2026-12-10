// Real implementations of the vi_tune interfaces (vi/tune/interfaces.h) over vi_core, vi_capture, vi_telemetry,
// vi_procctl and vi_runtime. Unit tests never use these: they inject fakes.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <map>
#include <mutex>
#include <thread>

#include "vi/capture/capture.h"
#include "vi/core/fs.h"
#include "vi/core/sha256.h"
#include "vi/core/timer.h"
#include "vi/core/win.h"
#include "vi/procctl/launch.h"
#include "vi/procctl/power_mode.h"
#include "vi/procctl/shaper.h"
#include "vi/runtime/cpu_bench.h"
#include "vi/runtime/probe.h"
#include "vi/runtime/thread_policy.h"
#include "vi/runtime/topology.h"
#include "vi/telemetry/environment.h"
#include "vi/telemetry/telemetry.h"
#include "vi/tune/inproc_frames.h"
#include "vi/tune/interfaces.h"

namespace vi::tune {

using json::Value;

// ---- environment helpers ------------------------------------------------------------------------------------------

json::Value to_json(const EnvironmentInfo& e) {
  Value o = Value::object();
  o["hags_enabled"] = e.hags_enabled ? Value(*e.hags_enabled) : Value();
  o["umd_version"] = e.umd_version;
  o["refresh_hz"] = e.refresh_hz;
  o["ac_online"] = e.ac_online ? Value(*e.ac_online) : Value();
  o["power_mode"] = e.power_mode;
  o["wsl_vm_running"] = e.wsl_vm_running;
  o["defender_cpu_s"] = e.defender_cpu_s ? Value(*e.defender_cpu_s) : Value();
  o["documents_on_onedrive"] = e.documents_on_onedrive ? Value(*e.documents_on_onedrive) : Value();
  o["os_build"] = e.os_build;
  o["fingerprint"] = e.fingerprint.clone();
  return o;
}

std::string environment_hash(const EnvironmentInfo& e) {
  Value o = Value::object();
  o["hags_enabled"] = e.hags_enabled ? Value(*e.hags_enabled) : Value();
  o["umd_version"] = e.umd_version;
  o["refresh_hz"] = e.refresh_hz;
  o["os_build"] = e.os_build;
  json::DumpOptions d;
  d.indent = 0;
  d.sort_keys = true;
  return vi::sha256_hex(o.dump(d));
}

namespace {

// ---- file system ----------------------------------------------------------------------------------------------
class RealFileSystem final : public IFileSystem {
 public:
  std::expected<std::string, std::string> read(const std::filesystem::path& p) override {
    auto r = vi::fs::read_file(p);
    if (!r) return std::unexpected(r.error().message);
    return std::move(*r);
  }
  std::expected<void, std::string> write_atomic(const std::filesystem::path& p, std::string_view bytes) override {
    auto r = vi::fs::atomic_write(p, bytes);
    if (!r) return std::unexpected(r.error().message);
    return {};
  }
  std::expected<void, std::string> remove(const std::filesystem::path& p) override {
    std::error_code ec;
    std::filesystem::remove(p, ec);
    if (ec) return std::unexpected(ec.message());
    return {};
  }
  bool exists(const std::filesystem::path& p) override {
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec);
  }
  std::expected<void, std::string> create_directories(const std::filesystem::path& p) override {
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    if (ec) return std::unexpected(ec.message());
    return {};
  }
  std::expected<std::vector<FileEntry>, std::string> list_files(const std::filesystem::path& root, size_t max_depth,
                                                                size_t max_files) override {
    std::vector<FileEntry> out;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec);
    if (ec) return std::unexpected(ec.message());
    for (; it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
      if (ec) break;
      if (static_cast<size_t>(it.depth()) >= max_depth) it.disable_recursion_pending();
      if (it->is_symlink(ec)) {
        it.disable_recursion_pending();  // links are never followed
        continue;
      }
      if (!it->is_regular_file(ec)) continue;
      out.push_back({it->path(), it->file_size(ec)});
      if (out.size() >= max_files) break;
    }
    std::sort(out.begin(), out.end(), [](const FileEntry& a, const FileEntry& b) { return a.path < b.path; });
    return out;
  }
  bool is_under_onedrive(const std::filesystem::path& p) override { return vi::fs::is_under_onedrive(p); }
};

// ---- clock ------------------------------------------------------------------------------------------------------
class RealClock final : public IClock {
 public:
  int64_t qpc_now() override { return vi::qpc_now(); }
  int64_t qpc_frequency() override { return vi::qpc_frequency(); }
  void sleep_ms(uint32_t ms) override { ::Sleep(ms); }
  uint64_t unix_ms() override {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const uint64_t t = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return (t - 116444736000000000ull) / 10000ull;  // FILETIME epoch 1601 -> Unix epoch, 100 ns -> ms
  }
};

// ---- elevation --------------------------------------------------------------------------------------------------
class RealElevation final : public IElevationProbe {
 public:
  std::expected<bool, std::string> is_elevated() override {
    auto e = procctl::token_is_elevated();
    if (!e) return std::unexpected(procctl::to_string(e.error()));
    return *e;
  }
};

std::wstring lower(std::wstring s) {
  for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
  return s;
}

// ---- launcher ---------------------------------------------------------------------------------------------------
class RealLauncher final : public IProcessLauncher {
 public:
  std::expected<LaunchedProcess, procctl::Error> launch_direct(const std::filesystem::path& exe, const std::wstring& args,
                                                               const std::filesystem::path& cwd,
                                                               const procctl::KnobRequest& pre_resume,
                                                               const procctl::LaunchPolicy& policy) override {
    auto r = procctl::launch_direct(exe, args, cwd, pre_resume, policy);
    if (!r) return std::unexpected(r.error());
    LaunchedProcess out;
    out.identity = r->identity;
    out.pre_resume_knobs = r->knobs;
    std::lock_guard lock(mu_);
    out.token = ++next_;
    children_.emplace(out.token, std::move(*r));
    return out;
  }
  std::expected<void, procctl::Error> launch_uri(const std::wstring& uri, const procctl::LaunchPolicy& policy) override {
    return procctl::launch_uri(uri, policy);
  }
  std::expected<LaunchedProcess, procctl::Error> wait_for_process(const std::vector<std::wstring>& image_names,
                                                                  std::chrono::milliseconds timeout,
                                                                  bool anti_cheat) override {
    std::vector<std::wstring> names;
    for (const auto& n : image_names) names.push_back(lower(n));
    procctl::Matcher m = [names](const procctl::ProcessInfo& p) {
      const std::wstring img = lower(p.identity.image_name);
      return std::find(names.begin(), names.end(), img) != names.end();
    };
    auto id = procctl::wait_for_process(m, timeout);
    if (!id) return std::unexpected(id.error());
    LaunchedProcess out;
    out.identity = *id;
    out.anti_cheat = anti_cheat;
    return out;
  }
  ExitWait wait_exit(const LaunchedProcess& p, std::chrono::milliseconds timeout) override {
    if (p.token) {
      HANDLE h = nullptr;
      {
        std::lock_guard lock(mu_);
        auto it = children_.find(p.token);
        if (it == children_.end()) return ExitWait::Error;
        h = it->second.process.get();
      }
      const DWORD w = WaitForSingleObject(h, static_cast<DWORD>(timeout.count()));
      return w == WAIT_OBJECT_0 ? ExitWait::Exited : w == WAIT_TIMEOUT ? ExitWait::TimedOut : ExitWait::Error;
    }
    // Anti-cheat targets: Toolhelp polling, no handle held for the run (procctl ExitWatcher PollToolhelp).
    procctl::ExitWatcher watcher(p.identity, p.anti_cheat ? procctl::WatchMode::PollToolhelp : procctl::WatchMode::WaitHandle);
    const procctl::WatchStatus s = watcher.wait(timeout);
    return s == procctl::WatchStatus::Exited ? ExitWait::Exited : ExitWait::TimedOut;
  }
  std::optional<uint32_t> exit_code(const LaunchedProcess& p) override {
    std::lock_guard lock(mu_);
    auto it = children_.find(p.token);
    if (!p.token || it == children_.end()) return std::nullopt;
    DWORD code = 0;
    if (!GetExitCodeProcess(it->second.process.get(), &code) || code == STILL_ACTIVE) return std::nullopt;
    return static_cast<uint32_t>(code);
  }
  std::expected<uint32_t, procctl::Error> request_close(const LaunchedProcess& p) override {
    return procctl::request_close(p.identity);
  }
  void release(LaunchedProcess& p) override {
    std::lock_guard lock(mu_);
    children_.erase(p.token);  // closes the job: KILL_ON_JOB_CLOSE ends a direct child that is still running
    p.token = 0;
  }
  std::expected<std::string, std::string> run_for_stdout(const std::filesystem::path& exe, const std::wstring& args,
                                                         std::chrono::milliseconds timeout) override {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, FALSE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return std::unexpected(vi::win32_error_string(GetLastError()));
    vi::UniqueHandle read_end(rd), write_end(wr);
    procctl::LaunchPolicy pol;
    pol.std_output = write_end.get();
    pol.create_no_window = true;
    auto child = procctl::launch_direct(exe, args, exe.parent_path(), procctl::KnobRequest{}, pol);
    write_end.reset();  // the child holds its own inherited copy: EOF arrives when it exits
    if (!child) return std::unexpected(procctl::to_string(child.error()));
    std::string out;
    const uint64_t deadline = GetTickCount64() + static_cast<uint64_t>(timeout.count());
    char buf[4096];
    while (true) {
      DWORD avail = 0;
      if (!PeekNamedPipe(read_end.get(), nullptr, 0, nullptr, &avail, nullptr)) break;  // broken pipe = EOF
      if (avail) {
        DWORD got = 0;
        if (!ReadFile(read_end.get(), buf, static_cast<DWORD>(std::min<size_t>(sizeof buf, avail)), &got, nullptr)) break;
        out.append(buf, got);
        if (out.size() > (size_t{16} << 20)) return std::unexpected("child output exceeds 16 MiB");
        continue;
      }
      if (GetTickCount64() > deadline) return std::unexpected("timed out waiting for the child");  // job kills it
      WaitForSingleObject(child->process.get(), 10);
    }
    DWORD code = 0;
    WaitForSingleObject(child->process.get(), 5000);
    if (GetExitCodeProcess(child->process.get(), &code) && code != 0)
      return std::unexpected("child exited with code " + std::to_string(code));
    return out;
  }

 private:
  std::mutex mu_;
  uint64_t next_ = 0;
  std::map<uint64_t, procctl::LaunchedProcess> children_;
};

// ---- process control --------------------------------------------------------------------------------------------
std::string file_version_of(const std::wstring& path) {
  if (path.empty()) return {};
  DWORD dummy = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &dummy);
  if (!size) return {};
  std::vector<uint8_t> data(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
  VS_FIXEDFILEINFO* info = nullptr;
  UINT len = 0;
  if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info || len < sizeof(VS_FIXEDFILEINFO))
    return {};
  return std::to_string(HIWORD(info->dwFileVersionMS)) + "." + std::to_string(LOWORD(info->dwFileVersionMS)) + "." +
         std::to_string(HIWORD(info->dwFileVersionLS)) + "." + std::to_string(LOWORD(info->dwFileVersionLS));
}

class RealProcCtl final : public IProcCtl {
 public:
  explicit RealProcCtl(UndoJournal& journal) : journal_(journal), shaper_(journal) {}
  std::vector<ProcessEntry> snapshot() override {
    procctl::SnapshotOptions o;
    o.query_details = false;  // Toolhelp only: no handle to any process (anti-cheat services included)
    std::vector<ProcessEntry> out;
    if (auto s = procctl::snapshot_processes(o))
      for (const procctl::ProcessInfo& p : *s) out.push_back({p.identity.pid, p.parent_pid, p.identity.image_name});
    return out;
  }
  std::optional<uint32_t> foreground_pid() override { return procctl::foreground_pid(); }
  std::expected<ProcessDetails, procctl::Error> details(uint32_t pid) override {
    auto id = procctl::identify(pid);
    if (!id) return std::unexpected(id.error());
    ProcessDetails d;
    d.identity = *id;
    d.file_version = file_version_of(id->image_path);
    return d;
  }
  procctl::KnobResult apply(const procctl::ProcessIdentity& id, const procctl::KnobRequest& request,
                            const procctl::ApplyPolicy& policy) override {
    return procctl::apply(id, request, policy);
  }
  std::expected<void, procctl::Error> restore(const procctl::KnobResult& result, UndoJournal& journal) override {
    return procctl::restore(result, journal);
  }
  procctl::ShapePlan shape_plan(const procctl::ProcessIdentity& target, const procctl::ShaperConfig& cfg) override {
    return shaper_.plan(target, cfg);
  }
  std::vector<procctl::ShapeApplied> shape_apply(const procctl::ShapePlan& plan) override { return shaper_.apply(plan); }
  std::vector<procctl::ShapeRestored> shape_restore() override { return shaper_.restore(); }
  std::string power_describe(const procctl::PowerModeRequest& request) override { return guard().describe(request); }
  std::expected<void, procctl::Error> power_apply(const procctl::PowerModeRequest& request) override {
    return guard().apply(request);
  }
  std::expected<void, procctl::Error> power_restore() override {
    if (!power_) return {};
    auto r = power_->restore();
    power_.reset();
    return r;
  }

 private:
  procctl::PowerModeGuard& guard() {
    if (!power_) power_ = std::make_unique<procctl::PowerModeGuard>(journal_);
    return *power_;
  }
  UndoJournal& journal_;
  procctl::BackgroundShaper shaper_;
  std::unique_ptr<procctl::PowerModeGuard> power_;
};

// ---- capture ----------------------------------------------------------------------------------------------------
class EtwCapture final : public ICapture {
 public:
  CaptureMode mode() const override { return CaptureMode::Etw; }
  std::expected<void, std::string> start(const std::vector<uint32_t>& pids) override {
    capture::CaptureConfig cfg;
    cfg.target_pids = pids;
    cfg.all_processes = pids.empty();
    auto r = cap_.start(cfg);
    if (!r) return std::unexpected(r.error().message + (r.error().owner_action.empty() ? "" : " (" + r.error().owner_action + ")"));
    return {};
  }
  void add_target_pid(uint32_t pid) override { cap_.add_target_pid(pid); }
  void stop(std::optional<int64_t> drain_until_qpc) override { cap_.stop(drain_until_qpc); }
  std::expected<CollectedFrames, std::string> collect(const std::filesystem::path&) override {
    CollectedFrames f;
    cap_.poll(f.records);
    return f;
  }
  capture::Health health() const override { return cap_.health(); }

 private:
  capture::EtwPresentCapture cap_;
};

class InprocCapture final : public ICapture {
 public:
  CaptureMode mode() const override { return CaptureMode::Inproc; }
  std::expected<void, std::string> start(const std::vector<uint32_t>& pids) override {
    pid_ = pids.empty() ? 0 : pids.front();
    return {};
  }
  void add_target_pid(uint32_t) override {}
  void stop(std::optional<int64_t>) override {}
  std::expected<CollectedFrames, std::string> collect(const std::filesystem::path& run_dir) override {
    auto text = vi::fs::read_file(run_dir / std::string(kInprocFramesFile));
    if (!text) return std::unexpected("frames_inproc.csv: " + text.error().message);
    auto f = parse_inproc_frames(*text, vi::qpc_frequency(), pid_);
    if (!f) return std::unexpected(f.error());
    CollectedFrames out;
    out.records = std::move(f->records);
    out.vblank_ms = f->vblank_ms;
    out.inproc_rows = f->rows;
    return out;
  }
  capture::Health health() const override { return {}; }

 private:
  uint32_t pid_ = 0;
};

class RealCaptureFactory final : public ICaptureFactory {
 public:
  CaptureAvailability availability(CaptureMode mode) override {
    CaptureAvailability a;
    if (mode == CaptureMode::Inproc) {
      a.available = true;
      return a;
    }
    if (mode != CaptureMode::Etw) {
      a.reason = "no capture";
      return a;
    }
    if (!capture::presentmon_available()) {
      a.reason = "this build has no PresentMon subset";
      a.owner_action = "fetch / promote PresentMon (tools/fetch_deps.py) and rebuild";
      return a;
    }
    const capture::PrivilegeReport p = capture::probe_capture_privilege();
    a.available = p.level != capture::CapturePrivilege::None;
    if (!a.available) {
      a.reason = "real-time ETW needs Performance Log Users membership or an elevated token";
      a.owner_action = p.owner_action;
    }
    return a;
  }
  std::unique_ptr<ICapture> create(CaptureMode mode) override {
    if (mode == CaptureMode::Etw) return std::make_unique<EtwCapture>();
    if (mode == CaptureMode::Inproc) return std::make_unique<InprocCapture>();
    return nullptr;
  }
  uint32_t stop_stale_sessions() override {
    const capture::StaleSessionReport r = capture::stop_stale_sessions();
    uint32_t n = 0;
    for (const auto& d : r.decisions)
      if (d.stop) ++n;
    return n >= r.stop_errors.size() ? n - static_cast<uint32_t>(r.stop_errors.size()) : 0;
  }
  std::string presentmon_commit() override { return std::string(capture::presentmon_commit()); }
};

// ---- telemetry --------------------------------------------------------------------------------------------------
class RealTelemetry final : public ITelemetry {
 public:
  std::expected<std::vector<telemetry::SourceInfo>, std::string> start() override {
    try {
      sampler_ = std::make_unique<telemetry::Sampler>(telemetry::SamplerConfig{});
      return sampler_->start();
    } catch (const std::exception& e) {
      sampler_.reset();
      return std::unexpected(e.what());
    }
  }
  void set_target_pid(std::optional<uint32_t> pid) override {
    if (sampler_) sampler_->set_target_pid(pid);
  }
  void stop() override {
    if (!sampler_) return;
    sampler_->stop();
    log_ = sampler_->snapshot();
    sampler_.reset();
  }
  telemetry::TelemetryLog log() const override { return sampler_ ? sampler_->snapshot() : log_; }
  telemetry::WindowSummary summarize(int64_t b, int64_t e) const override {
    return telemetry::summarize(log(), b, e, runtime::system_topology());
  }
  EnvironmentInfo environment() override {
    EnvironmentInfo e;
    const auto luid = telemetry::default_adapter_luid();
    if (!luid) return e;
    const telemetry::EnvironmentFingerprint fp = telemetry::query_environment(*luid);
    e.hags_enabled = fp.hags.enabled;
    e.umd_version = fp.umd_version;
    for (const auto& d : fp.displays)
      if (d.primary) e.refresh_hz = d.refresh_hz;
    e.ac_online = fp.ac_online;
    e.wsl_vm_running = fp.wsl_vm_running_heuristic;
    e.defender_cpu_s = fp.defender_cpu_s;
    e.documents_on_onedrive = fp.documents_on_onedrive_heuristic;
    e.os_build = std::to_string(fp.os.major) + "." + std::to_string(fp.os.minor) + "." + std::to_string(fp.os.build) +
                 (fp.os.ubr ? "." + std::to_string(*fp.os.ubr) : std::string());
    const Value power = runtime::probe_power();
    if (const Value* m = power.find("effective_power_mode"); m && m->as_string()) e.power_mode = *m->as_string();
    e.fingerprint = fp.to_json();
    return e;
  }
  double measure_pkg_w(double seconds) override {
    telemetry::SamplerConfig cfg;
    cfg.igcl = cfg.pdh = cfg.battery = cfg.power_mode = false;
    cfg.emi_hz = 10;
    try {
      telemetry::Sampler s(cfg);
      s.start();
      // summarize() needs samples on both sides of the window: one 10 Hz period of margin at each edge.
      ::Sleep(150);
      const int64_t b = vi::qpc_now();
      ::Sleep(static_cast<DWORD>(std::max(0.0, seconds) * 1000.0));
      const int64_t e = vi::qpc_now();
      ::Sleep(150);
      s.stop();
      return telemetry::summarize(s.snapshot(), b, e, runtime::system_topology()).pkg.avg_w;
    } catch (const std::exception&) {
      return std::numeric_limits<double>::quiet_NaN();
    }
  }
  void foreign_cpu_begin(const std::vector<uint32_t>& exclude_pids) override {
    telemetry::ForeignCpuSampler::Options o;
    o.exclude_pids = exclude_pids;
    o.exclude_pids.push_back(GetCurrentProcessId());
    foreign_ = std::make_unique<telemetry::ForeignCpuSampler>(o);
    foreign_->begin();
  }
  std::optional<double> foreign_cpu_end() override {
    if (!foreign_) return std::nullopt;
    const auto r = foreign_->end();
    foreign_.reset();
    return r.foreign_cpu_s;
  }

 private:
  std::unique_ptr<telemetry::Sampler> sampler_;
  telemetry::TelemetryLog log_;
  std::unique_ptr<telemetry::ForeignCpuSampler> foreign_;
};

}  // namespace

std::shared_ptr<IFileSystem> real_file_system() { return std::make_shared<RealFileSystem>(); }
std::shared_ptr<IClock> real_clock() { return std::make_shared<RealClock>(); }
std::shared_ptr<IElevationProbe> real_elevation_probe() { return std::make_shared<RealElevation>(); }
std::shared_ptr<IProcessLauncher> real_process_launcher() { return std::make_shared<RealLauncher>(); }
std::shared_ptr<IProcCtl> real_proc_ctl(UndoJournal& journal) { return std::make_shared<RealProcCtl>(journal); }
std::shared_ptr<ICaptureFactory> real_capture_factory() { return std::make_shared<RealCaptureFactory>(); }
std::shared_ptr<ITelemetry> real_telemetry() { return std::make_shared<RealTelemetry>(); }

CalibrationFn real_calibration(uint64_t iterations) {
  return [iterations]() {
    CalibrationSample s;
    // On a performance-class thread (soft CPU-set affinity from the OS topology, never fixed indices): the P-cores are
    // the ones that reach the 12 MB L3 and run the game, so their achieved clock is the relevant thermal covariate.
    std::thread t([&] {
      runtime::ThreadPolicy p;
      p.efficiency_class = runtime::system_topology().performance_class().efficiency_class;
      p.qos = runtime::QosLevel::High;
      (void)runtime::apply_thread_policy(p);
      s.qpc_begin = vi::qpc_now();
      const uint64_t rax = runtime::run_int_add_chain(iterations);
      s.qpc_end = vi::qpc_now();
      s.verified = rax == 64 * iterations;
    });
    t.join();
    s.ns = vi::qpc_to_ns(s.qpc_end - s.qpc_begin);
    return s;
  };
}

}  // namespace vi::tune
