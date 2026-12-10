#pragma once
// vi_tune error type and the process exit codes the vi_tune CLI maps them to (docs/PHASE1_DESIGN.md "tune_cli":
// 0 ok; 2 usage; 3 game running / settings locked; 4 manifest invalid; 5 capture mode unavailable; 6 pending journal;
// 7 elevated launch refused; 8 all runs invalid). Messages never contain absolute user paths: they name files by role
// or file name only.
#include <string>
#include <string_view>

namespace vi::tune {

enum class ExitCode : int {
  ok = 0,
  failure = 1,              // any other runtime failure (I/O, a backend error)
  usage = 2,                // malformed request (unknown knob, value out of range, budget, ...)
  game_running = 3,         // a target or launcher process is running: settings are locked
  manifest_invalid = 4,
  capture_unavailable = 5,
  pending_journal = 6,      // the undo journal has unrestored entries: run `vi_tune recover`
  elevated_launch = 7,      // the token is elevated and the launch mode is not manual
  all_runs_invalid = 8,
};
const char* to_string(ExitCode c);

struct TuneError {
  ExitCode exit = ExitCode::failure;
  std::string message;
};

inline TuneError make_error(ExitCode exit, std::string message) { return TuneError{exit, std::move(message)}; }
// "<exit-name>: <message>"
std::string to_string(const TuneError& e);

}  // namespace vi::tune
