#pragma once
// vi_tune command-line tool (docs/PHASE1_DESIGN.md "tune_cli").
//
//   vi_tune [--games-dir DIR] <command> ...   (vi_tune.exe only: DIR replaces config/games)
//   vi_tune doctor [--json] [--strict] [--capture etw|inproc|auto]
//   vi_tune games list | games show <id> [--json]
//   vi_tune plan <game> [--set k=v]... [--knob k=v1,v2]... [--plan ofat|grid|halving] [--reps N] [--shape]
//                [--power-mode M] [--dry-run] [--json] ...   (always a dry run: --dry-run is accepted, changes nothing)
//   vi_tune run <game> [--set k=v]... [--proc k=v]... [--frames N | --seconds S] [--capture auto|etw|inproc] ...
//   vi_tune sweep <game> --plan ofat|grid|halving --knob k=v1,v2... [--reps N] [--budget-min M]
//                [--objective smoothness|latency|efficiency|cadence_lock] [--capture auto|etw|inproc] [--frames N]
//                [--seed S] [--resume DIR] ...
//   vi_tune report <dir> [--json]
//   vi_tune recover [--dry-run] [--discard ID]
//   vi_tune learn <game> [--root DIR]... [--observe-seconds S]
//
// Exit codes (vi/tune/error.h): 0 ok; 1 other failure; 2 usage; 3 game running / settings locked; 4 manifest invalid;
// 5 capture mode unavailable; 6 pending journal; 7 elevated launch refused; 8 all runs invalid.
//
// Policies: vi_tune never launches anything while its token is elevated (or its elevation is unknown) except a manual
// launch by the owner; shaping and power-mode changes need explicit flags and print their dry run first; Ctrl+C stops a
// sweep between runs, restores everything and leaves it resumable; every change goes through the undo journal, and
// `recover` is the only way to clear it.
#include <atomic>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/undo_journal.h"
#include "vi/procctl/power_mode.h"
#include "vi/tune/interfaces.h"

namespace vi::tune::cli {

// The owner at the console: confirmations (IOwnerPrompt) plus free-text answers for learn mode and recover.
class OwnerConsole : public IOwnerPrompt {
 public:
  // One line typed by the owner; nullopt at end of input (a closed or redirected stdin never confirms anything).
  virtual std::optional<std::string> ask(std::string_view question) = 0;
};

// Console implementation over a pair of streams (vi_tune.exe: std::cin / std::cerr).
std::shared_ptr<OwnerConsole> stream_console(std::istream& in, std::ostream& out);

// Every external effect of vi_tune. A null member selects the real backend (vi/tune/interfaces.h real_*).
struct Backends {
  std::shared_ptr<IFileSystem> fs;
  std::shared_ptr<IClock> clock;
  std::shared_ptr<IProcessLauncher> launcher;
  std::shared_ptr<IElevationProbe> elevation;
  std::shared_ptr<ICaptureFactory> capture;
  std::shared_ptr<ITelemetry> telemetry;
  std::function<std::shared_ptr<IProcCtl>(UndoJournal&)> procctl;
  std::shared_ptr<procctl::PowerApi> power_api;  // journal recovery of power-mode entries
  CalibrationFn calibration;
};

struct Context {
  std::ostream* out = nullptr;  // results (JSON with --json)
  std::ostream* err = nullptr;  // progress, warnings, errors
  std::shared_ptr<OwnerConsole> console;
  std::filesystem::path games_dir;  // config/games
  std::filesystem::path bin_dir;    // {BIN_DIR}: where refrender.exe and vi_tune.exe live
  std::filesystem::path repo_dir;   // source tree (doctor: promoted third-party inputs); empty = unknown
  std::string git_commit;           // reproducibility block
  Backends backends;
  std::function<bool()> stop_requested;  // Ctrl+C (SetConsoleCtrlHandler in vi_tune.exe)
};

// Runs one command line (without the program name). Returns the process exit code.
int run(const std::vector<std::string>& args, Context& ctx);
std::string usage();

}  // namespace vi::tune::cli
