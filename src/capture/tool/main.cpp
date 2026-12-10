// vi_capture — PresentMon-compatible frame capture from ETW (docs/PHASE1_DESIGN.md "capture" (5)).
//
//   vi_capture (--pid N | --process-name X.exe | --etl FILE) [--timed S] [--out frames.csv]
//              [--summary s.json] [--no-gpu] [--session-name N] [--privilege] [--stop-stale]
//
//   --etl FILE         offline replay (no privilege needed); every process unless --pid filters
//   --pid N            live capture of process N (needs Performance Log Users or elevation)
//   --process-name X   live capture of every process with image name X (Toolhelp32 polled every 250 ms)
//   --timed S          live capture length in seconds (default: until Ctrl+C)
//   --out FILE         PresentMon-compatible CSV (default columns + vi_capture extras)
//   --summary FILE     summary.json (cadence statistics, latency, health, privilege, PresentMon commit)
//   --no-gpu           no GPU tracking (drops the MsGPU* columns)
//   --session-name N   ETW session name (default VI-Capture-<pid>)
//   --privilege        print the live-capture privilege report (JSON); alone: exit after printing
//   --stop-stale       stop stale VI-Capture-<pid> sessions of dead processes; alone: exit after it
//
// Exit codes: 0 ok, 1 capture/IO failure (including a real-time session that ended before it was stopped), 2
// usage, 3 capture finished but its health is invalid (events or buffers lost, overflowed presents).
// Ctrl+C / Ctrl+Break / console close stop the capture cleanly (the ETW session is always stopped). The console
// handler only signals; the main thread calls stop().
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cwchar>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "vi/capture/capture.h"
#include "vi/capture/frames.h"
#include "vi/core/fs.h"
#include "vi/core/json.h"
#include "vi/core/timer.h"
#include "vi/core/win.h"

namespace {

vi::UniqueHandle g_stop_event;  // manual-reset: a stop was requested
vi::UniqueHandle g_done_event;  // manual-reset: the session is stopped and outputs are written
std::atomic<int64_t> g_stop_qpc{0};

BOOL WINAPI on_console_ctrl(DWORD type) {
  switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
      g_stop_qpc.store(vi::qpc_now(), std::memory_order_relaxed);
      SetEvent(g_stop_event.get());
      return TRUE;
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
      // The process is terminated when this handler returns: give the main thread time to stop the session.
      g_stop_qpc.store(vi::qpc_now(), std::memory_order_relaxed);
      SetEvent(g_stop_event.get());
      WaitForSingleObject(g_done_event.get(), 4000);
      return TRUE;
    default:
      return FALSE;
  }
}

struct Args {
  std::optional<uint32_t> pid;
  std::wstring process_name;
  std::filesystem::path etl;
  double timed_s = 0;
  std::filesystem::path out_csv;
  std::filesystem::path summary;
  bool no_gpu = false;
  std::wstring session_name;
  bool privilege = false;
  bool stop_stale = false;
  bool has_source() const { return !etl.empty() || !process_name.empty() || pid.has_value(); }
};

void usage() {
  std::fputs(
      "usage: vi_capture (--pid N | --process-name X.exe | --etl FILE) [--timed S] [--out frames.csv]\n"
      "                  [--summary s.json] [--no-gpu] [--session-name N] [--privilege] [--stop-stale]\n",
      stderr);
}

std::optional<Args> parse(int argc, wchar_t** argv) {
  Args a;
  for (int i = 1; i < argc; ++i) {
    const std::wstring arg = argv[i];
    auto value = [&]() -> const wchar_t* {
      if (i + 1 >= argc || argv[i + 1][0] == L'\0') {
        std::fprintf(stderr, "error: %ls needs a value\n", arg.c_str());
        return nullptr;
      }
      return argv[++i];
    };
    if (arg == L"--pid") {
      const wchar_t* v = value();
      if (!v) return std::nullopt;
      wchar_t* end = nullptr;
      const unsigned long long n = std::wcstoull(v, &end, 10);
      if (!end || *end != L'\0' || n == 0 || n > UINT32_MAX) {
        std::fputs("error: --pid needs a process id\n", stderr);
        return std::nullopt;
      }
      a.pid = static_cast<uint32_t>(n);
    } else if (arg == L"--process-name") {
      const wchar_t* v = value();
      if (!v) return std::nullopt;
      a.process_name = v;
    } else if (arg == L"--etl") {
      const wchar_t* v = value();
      if (!v) return std::nullopt;
      a.etl = v;
    } else if (arg == L"--timed") {
      const wchar_t* v = value();
      if (!v) return std::nullopt;
      wchar_t* end = nullptr;
      a.timed_s = std::wcstod(v, &end);
      if (!end || *end != L'\0' || !(a.timed_s > 0.0) || a.timed_s > 86400.0) {
        std::fputs("error: --timed needs seconds in (0, 86400]\n", stderr);
        return std::nullopt;
      }
    } else if (arg == L"--out") {
      const wchar_t* v = value();
      if (!v) return std::nullopt;
      a.out_csv = v;
    } else if (arg == L"--summary") {
      const wchar_t* v = value();
      if (!v) return std::nullopt;
      a.summary = v;
    } else if (arg == L"--session-name") {
      const wchar_t* v = value();
      if (!v) return std::nullopt;
      a.session_name = v;
    } else if (arg == L"--no-gpu") {
      a.no_gpu = true;
    } else if (arg == L"--privilege") {
      a.privilege = true;
    } else if (arg == L"--stop-stale") {
      a.stop_stale = true;
    } else {
      std::fprintf(stderr, "error: unknown argument %ls\n", arg.c_str());
      return std::nullopt;
    }
  }
  const bool live_pid = a.pid.has_value() && a.etl.empty();
  const int sources = (a.etl.empty() ? 0 : 1) + (a.process_name.empty() ? 0 : 1) + (live_pid ? 1 : 0);
  if (sources > 1) {
    std::fputs("error: give one of --pid, --process-name, --etl (--pid may filter an --etl replay)\n", stderr);
    return std::nullopt;
  }
  if (sources == 0 && !a.privilege && !a.stop_stale) return std::nullopt;
  return a;
}

void print_json(const vi::json::Value& v) {
  const std::string text = v.dump(2);
  std::fwrite(text.data(), 1, text.size(), stdout);
  std::fputc('\n', stdout);
}

vi::json::Value privilege_json(const vi::capture::PrivilegeReport& p) {
  vi::json::Value v = vi::json::Value::object();
  v["level"] = vi::capture::to_string(p.level);
  v["elevated"] = p.elevated;
  v["perf_log_users_member"] = p.perf_log_users_member;
  v["admin_deny_only"] = p.admin_deny_only;
  v["query_error"] = p.query_error;
  v["owner_action"] = p.owner_action;
  return v;
}

int do_stop_stale() {
  const auto report = vi::capture::stop_stale_sessions();
  vi::json::Value v = vi::json::Value::object();
  v["query_error"] = report.query_error;
  vi::json::Value decisions = vi::json::Value::array();
  for (const auto& d : report.decisions) {
    vi::json::Value e = vi::json::Value::object();
    e["name"] = vi::to_utf8(d.name);
    e["pid"] = d.pid;
    e["stop"] = d.stop;
    e["reason"] = d.reason;
    decisions.push(e);
  }
  v["decisions"] = decisions;
  vi::json::Value errors = vi::json::Value::array();
  for (const auto& [name, code] : report.stop_errors) {
    vi::json::Value e = vi::json::Value::object();
    e["name"] = vi::to_utf8(name);
    e["error"] = code;
    e["message"] = vi::win32_error_string(code);
    errors.push(e);
  }
  v["stop_errors"] = errors;
  print_json(v);
  return report.query_error == 0 && report.stop_errors.empty() ? 0 : 1;
}

bool write_output(const std::filesystem::path& path, std::string_view bytes, const char* what) {
  auto r = vi::fs::atomic_write(path, bytes);
  if (!r) {
    std::fprintf(stderr, "error: cannot write the %s: %s\n", what, r.error().message.c_str());
    return false;
  }
  return true;
}

int run(const Args& args) {
  int exit_code = 0;
  const auto privilege = vi::capture::probe_capture_privilege();
  if (args.privilege) print_json(privilege_json(privilege));
  if (args.stop_stale) exit_code = do_stop_stale();
  if (!args.has_source()) return exit_code;

  vi::capture::CaptureConfig cfg;
  cfg.session_name = args.session_name;
  if (args.no_gpu) {
    cfg.track_gpu = false;
    cfg.track_gpu_video = false;
  }
  const bool realtime = args.etl.empty();
  if (!realtime) {
    cfg.etl_in = args.etl;
    if (args.pid) cfg.target_pids = {*args.pid};
    else cfg.all_processes = true;
  } else if (args.pid) {
    cfg.target_pids = {*args.pid};
  }

  const vi::Stopwatch clock;
  std::set<uint32_t> known;
  if (realtime && !args.process_name.empty()) {
    std::fprintf(stderr, "waiting for %ls (Ctrl+C to cancel)...\n", args.process_name.c_str());
    for (;;) {
      for (uint32_t pid : vi::capture::find_processes_by_name(args.process_name)) known.insert(pid);
      if (!known.empty()) break;
      if (WaitForSingleObject(g_stop_event.get(), 250) == WAIT_OBJECT_0) return exit_code;
      if (args.timed_s > 0 && clock.elapsed_ms() >= args.timed_s * 1000.0) {
        std::fprintf(stderr, "error: %ls did not start within --timed\n", args.process_name.c_str());
        return 1;
      }
    }
    cfg.target_pids.assign(known.begin(), known.end());
  }

  vi::capture::EtwPresentCapture capture;
  if (auto started = capture.start(cfg); !started) {
    const auto& e = started.error();
    std::fprintf(stderr, "error: %s (win32 %u)\n", e.message.c_str(), e.code);
    if (!e.owner_action.empty()) std::fprintf(stderr, "owner action: %s\n", e.owner_action.c_str());
    return 1;
  }
  const int64_t begin_qpc = vi::qpc_now();
  std::vector<vi::capture::FrameRecord> records;
  std::optional<int64_t> drain;
  bool ended_by_itself = false;  // real-time only: ProcessTrace returned before we asked it to stop
  const vi::Stopwatch capture_clock;
  for (;;) {
    capture.poll(records);
    if (capture.finished()) {
      // ETL: the end of the file. Real-time: the session was stopped from outside (another tool, a stale-session
      // sweep) or trace processing failed; nothing more can arrive, so do not wait for Ctrl+C / --timed.
      ended_by_itself = realtime;
      break;
    }
    if (WaitForSingleObject(g_stop_event.get(), 250) == WAIT_OBJECT_0) {
      if (realtime) drain = g_stop_qpc.load(std::memory_order_relaxed);
      break;
    }
    if (realtime && args.timed_s > 0 && capture_clock.elapsed_ms() >= args.timed_s * 1000.0) {
      drain = vi::qpc_now();
      break;
    }
    if (realtime && !args.process_name.empty()) {
      for (uint32_t pid : vi::capture::find_processes_by_name(args.process_name)) {
        if (known.insert(pid).second) capture.add_target_pid(pid);
      }
    }
  }
  capture.stop(drain);
  capture.poll(records);
  const auto health = capture.health();

  if (!args.out_csv.empty()) {
    if (!write_output(args.out_csv, vi::capture::write_frames_csv(records, capture.config()), "CSV")) exit_code = 1;
  }
  if (!args.summary.empty()) {
    vi::capture::SummaryContext ctx;
    ctx.health = health;
    ctx.privilege = privilege;
    ctx.source = realtime ? "realtime" : "etl";
    if (realtime) {
      ctx.qpc_begin = static_cast<uint64_t>(begin_qpc);
      ctx.qpc_end = static_cast<uint64_t>(drain.value_or(vi::qpc_now()));
    }
    std::string text = vi::capture::summarize(records, ctx).dump(2);
    text.push_back('\n');
    if (!write_output(args.summary, text, "summary")) exit_code = 1;
  }

  std::fprintf(stderr, "vi_capture: %zu records, events_lost=%llu buffers_lost=%llu overflowed_presents=%llu (%s)\n",
               records.size(), static_cast<unsigned long long>(health.events_lost),
               static_cast<unsigned long long>(health.buffers_lost),
               static_cast<unsigned long long>(health.overflowed_presents), health.valid() ? "valid" : "INVALID");
  if (ended_by_itself) {
    // The records up to that point are written above, but the run is incomplete: never report it as a success.
    std::fprintf(stderr, "error: the real-time ETW session ended before the capture was stopped (ProcessTrace %u)\n",
                 capture.process_trace_status());
    if (exit_code == 0) exit_code = 1;
  }
  if (exit_code == 0 && !health.valid()) exit_code = 3;
  return exit_code;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  const auto args = parse(argc, argv);
  if (!args) {
    usage();
    return 2;
  }
  g_stop_event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  g_done_event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!g_stop_event || !g_done_event) {
    std::fputs("error: CreateEventW failed\n", stderr);
    return 1;
  }
  SetConsoleCtrlHandler(&on_console_ctrl, TRUE);
  int code = 1;
  try {
    code = run(*args);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    code = 1;
  }
  SetEvent(g_done_event.get());
  return code;
}
