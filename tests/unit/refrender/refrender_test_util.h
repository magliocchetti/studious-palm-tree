#pragma once
// Shared helpers for the refrender tests.
#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "vi/core/fs.h"
#include "vi/core/test.h"
#include "vi/core/win.h"
#include "vi/refrender/renderer.h"
#include "vi/refrender/settings.h"

namespace vi::refrender::test {

inline std::filesystem::path exe_dir() {
  wchar_t buf[MAX_PATH * 4];
  const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
  return std::filesystem::path(std::wstring(buf, n)).parent_path();
}

// CTest sets VI_NATIVE_DATA_DIR per test (tests/unit/refrender/CMakeLists.txt). A manual run without it must not
// touch the real per-user directory either: fall back to a directory next to the test executable.
inline std::filesystem::path ensure_test_data_dir() {
  wchar_t buf[1024];
  const DWORD n = GetEnvironmentVariableW(vi::fs::kDataDirEnv, buf, static_cast<DWORD>(std::size(buf)));
  if (n == 0 || n >= std::size(buf)) {
    const std::filesystem::path p = exe_dir() / L"refrender_test_data";
    SetEnvironmentVariableW(vi::fs::kDataDirEnv, p.c_str());
  }
  std::filesystem::path d = vi::fs::data_dir();
  std::error_code ec;
  std::filesystem::create_directories(d, ec);
  return d;
}

// A light scene (tests assert correctness, never speed).
inline Settings light_settings() {
  Settings s;
  s.set("object_count", 2000);
  s.set("particle_count", 20000);
  s.set("shading_iterations", 8);
  s.set("cpu_sim_iterations", 200);
  s.set("cpu_workers", 2);
  return s;
}

inline RunOptions headless_options(const Settings& s, uint64_t frames, uint32_t w = 320, uint32_t h = 200) {
  RunOptions o;
  o.settings = s;
  o.mode = RunMode::Headless;
  o.headless_width = w;
  o.headless_height = h;
  o.bench_frames = frames;
  return o;
}

// run() that turns "no hardware adapter" / "no window" into a skip (exit 77 when every case skips).
inline RunResult run_or_skip(const RunOptions& o) {
  RunResult r = run(o);
  if (r.exit_code == kExitError && r.error.rfind("no hardware D3D12 adapter", 0) == 0) VI_SKIP(r.error);
  if (r.exit_code == kExitError && r.error.rfind("window: ", 0) == 0) VI_SKIP("no interactive desktop: " + r.error);
  if (r.exit_code != kExitOk) std::printf("  run failed: exit %d (%s): %s\n", r.exit_code, r.exit_reason.c_str(),
                                          r.error.c_str());
  return r;
}

// True when this process can reach the interactive input desktop (a logged-on, unlocked session).
inline bool interactive_desktop() {
  HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (!d) return false;
  CloseDesktop(d);
  return true;
}

struct ProcessResult {
  DWORD exit_code = 0xFFFFFFFFu;
  std::string out;
};

// Runs refrender.exe (next to the test executable) with `args`; captures stdout. Inherits the environment.
inline std::optional<ProcessResult> run_refrender_exe(const std::wstring& args) {
  const std::filesystem::path exe = exe_dir() / L"refrender.exe";
  if (!std::filesystem::exists(exe)) return std::nullopt;
  SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) return std::nullopt;
  vi::UniqueHandle read_end(rd), write_end(wr);
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = wr;
  si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  std::wstring cmd = L"\"" + exe.wstring() + L"\" " + args;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    return std::nullopt;
  vi::UniqueHandle proc(pi.hProcess), thread(pi.hThread);
  write_end.reset();  // the child holds the only write handle now: ReadFile ends at its exit
  ProcessResult r;
  char chunk[4096];
  DWORD got = 0;
  while (ReadFile(read_end.get(), chunk, sizeof chunk, &got, nullptr) && got > 0) r.out.append(chunk, got);
  WaitForSingleObject(proc.get(), 120000);
  GetExitCodeProcess(proc.get(), &r.exit_code);
  return r;
}

}  // namespace vi::refrender::test
