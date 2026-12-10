// Helper child for tests/unit/procctl, built twice: vi_procctl_child.exe and procctl_dummy.exe (same code; the second
// name does not match the BackgroundShaper's "vi_*" exclusion, so tests can shape it).
//
// Line protocol (stdin -> one JSON line on stdout per input line; exits on EOF):
//   report  : the self-report below (cheap)
//   sample  : the self-report plus "initial_thread": processor samples of the initial thread
//   thread  : "sample" plus "new_thread": a thread created NOW samples its processors
//   spawn   : the self-report plus "spawned_pid": a grandchild (this same exe) whose stdin this process holds
//   window  : the self-report plus "window": a hidden top-level window; WM_CLOSE exits the process with code 7
//   crash   : TerminateProcess(GetCurrentProcess(), 3) — no destructors, no atexit handlers, no reply
// Self-report: GetProcessDefaultCpuSets, GetPriorityClass, ProcessPowerThrottling, memory priority and the initial
// thread's GetThreadSelectedCpuSets; "sample"/"thread" add the processors a thread was sampled on
// (GetCurrentProcessorNumberEx, as "group:number") and their CPU-set IDs. The processor sampling runs only on request
// (not on every "report"): a shaped, de-prioritised child on a loaded machine must still answer a plain report fast.
//
// Other modes:
//   --spawn-child                          at start, spawn one grandchild (as `spawn`), then run the line protocol
//   --journal-crash <dir> <power-file> <pid> <create_time>
//        opens an UndoJournal in <dir>, applies a PowerModeGuard (file-backed fake PowerApi) and a BackgroundShaper
//        plan allow-listed to <pid>, prints "applied <n>" and calls TerminateProcess on itself (a crash).
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iostream>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "procctl_test_support.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/power_mode.h"
#include "vi/procctl/procctl.h"
#include "vi/procctl/shaper.h"
#include "vi/runtime/thread_policy.h"
#include "vi/runtime/topology.h"

namespace {

using vi::json::Value;
namespace rt = vi::runtime;

std::vector<vi::UniqueHandle> g_grandchild_stdin;  // write ends kept open: grandchildren exit when we do

Value ids_json(const std::vector<uint32_t>& ids) {
  Value a = Value::array();
  for (uint32_t id : ids) a.push(id);
  return a;
}

// Samples the CPU-set IDs of the processors the calling thread runs on. Sleep(1) / SwitchToThread give the scheduler
// many chances to place the thread again.
Value sample_processors() {
  std::set<uint32_t> seen;
  std::set<std::string> processors;  // "group:number" as reported by GetCurrentProcessorNumberEx
  std::set<std::string> unknown;
  const auto& topo = rt::system_topology();
  for (int i = 0; i < 400; ++i) {
    uint16_t g = 0;
    uint8_t n = 0;
    rt::current_processor(g, n);  // GetCurrentProcessorNumberEx (vi_runtime topology.cpp)
    processors.insert(std::to_string(g) + ":" + std::to_string(n));
    if (const auto* cs = topo.find_by_processor(g, n)) {
      seen.insert(cs->id);
    } else {
      unknown.insert(std::to_string(g) + ":" + std::to_string(n));
    }
    if (i % 50 == 49) {
      Sleep(1);
    } else {
      SwitchToThread();
    }
  }
  Value v;
  v["cpu_sets_seen"] = ids_json(std::vector<uint32_t>(seen.begin(), seen.end()));
  Value pn = Value::array();
  for (const auto& s : processors) pn.push(s);
  v["processors_seen"] = pn;
  Value u = Value::array();
  for (const auto& s : unknown) u.push(s);
  v["unknown_processors"] = u;
  v["samples"] = 400;
  return v;
}

Value self_report() {
  Value r;
  r["pid"] = static_cast<uint64_t>(GetCurrentProcessId());
  uint32_t err = 0;
  if (auto c = rt::get_process_default_cpu_sets(nullptr, &err)) {
    std::sort(c->begin(), c->end());
    r["default_cpu_sets"] = ids_json(*c);
  } else {
    r["default_cpu_sets_error"] = err;
  }
  if (auto p = rt::get_priority_class(nullptr, &err)) r["priority_class"] = *p;
  else r["priority_class_error"] = err;
  if (auto t = rt::get_process_power_throttling(nullptr, &err)) {
    Value p;
    p["version"] = t->version;
    p["control_mask"] = t->control_mask;
    p["state_mask"] = t->state_mask;
    r["power_throttling"] = p;
  } else {
    r["power_throttling_error"] = err;
  }
  if (auto m = rt::get_process_memory_priority(nullptr, &err)) r["memory_priority"] = *m;
  else r["memory_priority_error"] = err;
  // This function always runs on the initial thread (wmain's thread).
  r["initial_thread_selected_cpu_sets"] = ids_json(rt::get_thread_cpu_sets(nullptr));
  return r;
}

// Processor samples of the initial thread (only on request: a shaped, de-prioritised child on a loaded machine
// must still answer a plain report quickly).
Value initial_thread_report() {
  Value it = sample_processors();
  it["selected_cpu_sets"] = ids_json(rt::get_thread_cpu_sets(nullptr));
  return it;
}

Value new_thread_report() {
  Value out;
  std::thread t([&] {
    Value v = sample_processors();
    v["selected_cpu_sets"] = ids_json(rt::get_thread_cpu_sets(nullptr));
    out = v;
  });
  t.join();
  return out;
}

uint32_t spawn_grandchild(const std::wstring& args = {}) {
  std::wstring self(32768, L'\0');
  self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
  HANDLE r = nullptr, w = nullptr;
  if (!CreatePipe(&r, &w, nullptr, 0)) return 0;
  vi::UniqueHandle read_end(r), write_end(w);
  vi::UniqueHandle nul(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                   OPEN_EXISTING, 0, nullptr));
  PROCESS_INFORMATION pi{};
  // No job attribute: the grandchild inherits this process's job (the test's kill-on-close job).
  if (!vi::procctl::testing::spawn_process(self, args, nullptr, read_end.get(), nul.get(), nul.get(), pi)) return 0;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  g_grandchild_stdin.push_back(std::move(write_end));
  return static_cast<uint32_t>(pi.dwProcessId);
}

// "window": a hidden top-level window on its own thread; WM_CLOSE ends the process with exit code 7, so a test can
// see that request_close() reached it.
LRESULT CALLBACK window_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_CLOSE) {
    std::fflush(stdout);
    ExitProcess(7);
  }
  return DefWindowProcW(w, msg, wp, lp);
}

// State shared with the detached window thread: static storage, so a timed-out wait can never leave the thread
// writing into a dead stack frame.
std::atomic<int> g_window_state{0};  // 0 = not opened, 1 = window created, 2 = creation failed
HANDLE g_window_ready = nullptr;     // manual-reset event, kept for the process lifetime

bool open_window() {
  if (g_window_state.load() == 1) return true;
  if (!g_window_ready) {
    g_window_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread([] {
      WNDCLASSW wc{};
      wc.lpfnWndProc = &window_proc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.lpszClassName = L"vi_procctl_test_window";
      RegisterClassW(&wc);
      HWND w = CreateWindowExW(0, wc.lpszClassName, L"procctl test window", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64,
                               nullptr, nullptr, wc.hInstance, nullptr);
      g_window_state.store(w ? 1 : 2);
      SetEvent(g_window_ready);
      MSG m;
      while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
      }
    }).detach();
  }
  WaitForSingleObject(g_window_ready, 30000);
  return g_window_state.load() == 1;
}

int journal_crash(int argc, wchar_t** argv) {
  using namespace vi::procctl;
  if (argc < 6) return 64;
  const std::filesystem::path dir = argv[2];
  const std::filesystem::path power_file = argv[3];
  const uint32_t pid = static_cast<uint32_t>(std::wcstoul(argv[4], nullptr, 10));
  const uint64_t create_time = std::wcstoull(argv[5], nullptr, 10);
  try {
    vi::UndoJournal journal(dir);
    auto api = std::make_shared<testing::FilePowerApi>(power_file);
    PowerModeGuard guard(journal, api, PowerModeGuard::Options{.watch_effective_mode = false});
    if (auto r = guard.apply(PowerModeRequest{PowerMode::BestPerformance, PowerMode::BestPerformance}); !r) {
      std::fprintf(stderr, "journal-crash: power mode apply failed: %s\n", r.error().message.c_str());
      return 2;
    }
    auto self = identify(GetCurrentProcessId());
    if (!self) return 3;
    BackgroundShaper shaper(journal);
    ShaperConfig cfg;
    cfg.below_normal_priority = true;
    cfg.low_memory_priority = true;
    cfg.allow_pids = std::vector<uint32_t>{pid};
    const ShapePlan plan = shaper.plan(*self, cfg);
    if (plan.entries.size() != 1 || plan.entries[0].identity.create_time != create_time) {
      std::fprintf(stderr, "journal-crash: unexpected plan:\n%s\n", to_json(plan).dump(2).c_str());
      return 4;
    }
    const auto applied = shaper.apply(plan);
    if (applied.size() != 1 || applied[0].error.failed()) return 5;
    std::printf("applied %zu\n", applied.size());
    std::fflush(stdout);
    // Simulated crash: neither the guard's destructor nor the journal's nor any atexit handler runs.
    TerminateProcess(GetCurrentProcess(), 3);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "journal-crash: %s\n", e.what());
    return 6;
  }
  return 7;  // unreachable
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc >= 2 && std::wcscmp(argv[1], L"--journal-crash") == 0) return journal_crash(argc, argv);
  if (argc >= 2 && std::wcscmp(argv[1], L"--spawn-child") == 0) spawn_grandchild();
  std::string line;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line == "crash") TerminateProcess(GetCurrentProcess(), 3);
    Value rep = self_report();
    if (line == "sample" || line == "thread") rep["initial_thread"] = initial_thread_report();
    if (line == "thread") rep["new_thread"] = new_thread_report();
    if (line == "spawn") rep["spawned_pid"] = static_cast<uint64_t>(spawn_grandchild(L"--spawn-child"));
    if (line == "window") rep["window"] = open_window();
    const std::string out = rep.dump(0) + "\n";
    std::fwrite(out.data(), 1, out.size(), stdout);
    std::fflush(stdout);
  }
  return 0;
}
