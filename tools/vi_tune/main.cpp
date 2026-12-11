// vi_tune.exe (see cli.h). The image must be named vi_tune.exe: capture's stale-session sweep treats a VI-Capture-<pid>
// session as live only when <pid> runs a vi_*.exe image (vi::capture::is_capture_image_name).
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "cli.h"
#include "vi/core/win.h"

namespace {

std::atomic<bool> g_stop{false};

// Ctrl+C / Ctrl+Break: ask the sweep to stop after the current run (it then restores every change and stays
// resumable). Returning TRUE keeps the default handler from ending the process mid-run. Console close, logoff and
// shutdown cannot be deferred: they fall through to the default handler, and `vi_tune recover` restores the journal.
BOOL WINAPI on_console_ctrl(DWORD type) {
  if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
  if (!g_stop.exchange(true))
    std::fputs("\nvi_tune: stop requested: finishing the current run, then restoring state (the sweep stays resumable)\n",
               stderr);
  return TRUE;
}

// A title launched directly shares vi_tune's console, so a Ctrl+C typed there reaches it too. Without a handler of its
// own it ends mid-run (refrender exits with STATUS_CONTROL_C_EXIT): the sweep journals that run as invalid and
// --resume never repeats it. A process created while its parent ignores Ctrl+C inherits that state
// (SetConsoleCtrlHandler, Microsoft Learn), so direct launches happen inside such a window and only on_console_ctrl
// sees the signal. Ctrl+Break and closing the console still reach the title.
class CtrlCShieldedLauncher final : public vi::tune::IProcessLauncher {
 public:
  explicit CtrlCShieldedLauncher(std::shared_ptr<IProcessLauncher> inner) : inner_(std::move(inner)) {}
  std::expected<vi::tune::LaunchedProcess, vi::procctl::Error> launch_direct(const std::filesystem::path& exe,
                                                                             const std::wstring& args,
                                                                             const std::filesystem::path& cwd,
                                                                             const vi::procctl::KnobRequest& pre_resume,
                                                                             const vi::procctl::LaunchPolicy& policy) override {
    const bool shielded = SetConsoleCtrlHandler(nullptr, TRUE) != FALSE;
    auto r = inner_->launch_direct(exe, args, cwd, pre_resume, policy);
    if (shielded) SetConsoleCtrlHandler(nullptr, FALSE);
    return r;
  }
  std::expected<void, vi::procctl::Error> launch_uri(const std::wstring& uri, const vi::procctl::LaunchPolicy& policy) override {
    return inner_->launch_uri(uri, policy);
  }
  std::expected<vi::tune::LaunchedProcess, vi::procctl::Error> wait_for_process(const std::vector<std::wstring>& image_names,
                                                                                std::chrono::milliseconds timeout,
                                                                                bool anti_cheat) override {
    return inner_->wait_for_process(image_names, timeout, anti_cheat);
  }
  vi::tune::ExitWait wait_exit(const vi::tune::LaunchedProcess& p, std::chrono::milliseconds timeout) override {
    return inner_->wait_exit(p, timeout);
  }
  std::optional<uint32_t> exit_code(const vi::tune::LaunchedProcess& p) override { return inner_->exit_code(p); }
  std::expected<uint32_t, vi::procctl::Error> request_close(const vi::tune::LaunchedProcess& p) override {
    return inner_->request_close(p);
  }
  void release(vi::tune::LaunchedProcess& p) override { inner_->release(p); }
  std::expected<std::string, std::string> run_for_stdout(const std::filesystem::path& exe, const std::wstring& args,
                                                         std::chrono::milliseconds timeout) override {
    return inner_->run_for_stdout(exe, args, timeout);  // CREATE_NO_WINDOW: its own console, never signalled from ours
  }

 private:
  std::shared_ptr<IProcessLauncher> inner_;
};

std::filesystem::path exe_dir() {
  std::wstring buf(MAX_PATH, L'\0');
  while (true) {
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) return std::filesystem::path(buf.substr(0, n)).parent_path();
    buf.resize(buf.size() * 2);
  }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.push_back(vi::to_utf8(argv[i]));
  SetConsoleOutputCP(CP_UTF8);
  SetConsoleCtrlHandler(on_console_ctrl, TRUE);
  // Children started without explicit std handles (the titles vi_tune launches) take the process's STD_OUTPUT handle:
  // point it at stderr so their console output never mixes into vi_tune's machine-readable stdout (--json). The CRT
  // bound std::cout to the original handle at startup, so vi_tune's own results still go to stdout.
  if (HANDLE err = GetStdHandle(STD_ERROR_HANDLE); err && err != INVALID_HANDLE_VALUE) SetStdHandle(STD_OUTPUT_HANDLE, err);

  vi::tune::cli::Context ctx;
  ctx.out = &std::cout;
  ctx.err = &std::cerr;
  ctx.console = vi::tune::cli::stream_console(std::cin, std::cerr);
  ctx.bin_dir = exe_dir();
  ctx.repo_dir = std::filesystem::path(vi::to_wide(VI_TUNE_SOURCE_DIR));
  ctx.games_dir = ctx.repo_dir / "config" / "games";
  ctx.git_commit = VI_TUNE_GIT_COMMIT;
  ctx.stop_requested = [] { return g_stop.load(); };
  ctx.backends.launcher = std::make_shared<CtrlCShieldedLauncher>(vi::tune::real_process_launcher());
  // Global option: --games-dir DIR (before the command) replaces config/games.
  if (args.size() >= 2 && args[0] == "--games-dir") {
    ctx.games_dir = std::filesystem::path(vi::to_wide(args[1]));
    args.erase(args.begin(), args.begin() + 2);
  }
  return vi::tune::cli::run(args, ctx);
}
