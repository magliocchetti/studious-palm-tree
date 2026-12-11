#pragma once
// Internal to vi_tune: argument parsing, the per-invocation environment shared by the commands, and the command entry
// points (one translation unit per command group).
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cli.h"
#include "vi/core/json.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/adapter.h"
#include "vi/tune/error.h"
#include "vi/tune/manifest.h"
#include "vi/tune/orchestrator.h"
#include "vi/tune/planner.h"
#include "vi/tune/report.h"

namespace vi::tune::cli {

// ---- arguments --------------------------------------------------------------------------------------------------
struct ArgSpec {
  std::vector<std::string_view> flags;     // --name
  std::vector<std::string_view> values;    // --name VALUE (the last occurrence wins)
  std::vector<std::string_view> repeated;  // --name VALUE (every occurrence kept, in order)
  size_t min_positional = 0, max_positional = 0;
};

struct Args {
  std::vector<std::string> positional;
  std::map<std::string, std::vector<std::string>, std::less<>> values;
  std::set<std::string, std::less<>> flags;
  bool has(std::string_view flag) const { return flags.contains(flag); }
  bool given(std::string_view option) const { return values.contains(option); }
  const std::string* value(std::string_view option) const;
  std::vector<std::string> all(std::string_view option) const;
};

std::expected<Args, TuneError> parse_args(std::span<const std::string> args, const ArgSpec& spec);
std::expected<uint64_t, TuneError> parse_uint(std::string_view option, std::string_view text, uint64_t lo, uint64_t hi);
std::expected<double, TuneError> parse_number(std::string_view option, std::string_view text, double lo, double hi);
// The option's value parsed as an unsigned integer in [lo, hi]; `fallback` when the option is absent.
std::expected<uint64_t, TuneError> uint_option(const Args& a, std::string_view option, uint64_t fallback, uint64_t lo,
                                               uint64_t hi);

// ---- environment ------------------------------------------------------------------------------------------------
// One invocation: the services (real or injected) and, for commands that may change anything, the undo journal with
// every restorer registered (vi::tune::register_restorers).
struct Env {
  explicit Env(Context& c) : ctx(c) {}
  Context& ctx;
  std::unique_ptr<UndoJournal> journal;
  Services s;
  std::ostream& out() { return *ctx.out; }
  std::ostream& err() { return *ctx.err; }
};
std::expected<std::unique_ptr<Env>, TuneError> open_env(Context& ctx, bool with_journal);

// Prints "vi_tune: <exit-name>: <message>" and returns the exit code.
int report_error(Context& ctx, const TuneError& e);
void print_json(std::ostream& os, const json::Value& v);

// config/games/<id>.json (+ overlay). With knobs_from, the knobs printed by the title's own executable are added
// (vi::tune::load_knobs_from). That is a direct launch, so it is skipped while the token is elevated or its state is
// unknown: `notes` then says why the knobs are missing.
std::expected<GameManifest, TuneError> load_game(Env& e, std::string_view id, std::vector<std::string>& notes);

// Ids of config/games/*.json (not *.local.json, not the _template), sorted.
std::vector<std::string> list_game_ids(Env& e);

// What an undo-journal entry changed, safe to print: settings_file keys are absolute paths (they can contain the user
// name), so only their file name is shown.
std::string journal_entry_label(const JournalEntry& e);

// ---- run specs ---------------------------------------------------------------------------------------------------
// Shared by plan / run / sweep: --launch-mode, --frames | --seconds, --warmup, --capture, --proc k=v, --shape,
// --power-mode, --cooldown. Defaults: fixed-work (frames) benchmarks measure 2400 frames after 240 warmup frames
// (2400 >= 1901, the tail_frames gate's minimum for a 1 % low with >= 20 tail frames, vi/tune/gates.h); timed runs
// measure 90 s after 15 s (2700 >= 1901 app frames even at the 30 fps cadence_lock target, Decision E).
inline constexpr uint32_t kDefaultFrames = 2400, kDefaultWarmupFrames = 240;
inline constexpr uint32_t kDefaultSeconds = 90, kDefaultWarmupSeconds = 15;
extern const std::vector<std::string_view> kRunSpecValues;  // option names of base_spec()
extern const std::vector<std::string_view> kRunSpecRepeated;
extern const std::vector<std::string_view> kRunSpecFlags;
std::expected<RunSpec, TuneError> base_spec(const GameManifest& m, const Args& a);
// "best_efficiency" | "balanced" | "best_performance" (procctl::to_string(PowerMode)); nullopt for anything else.
std::optional<procctl::PowerMode> parse_power_mode(std::string_view text);
// --set k=v, in order, typed by the knob (unknown or read-only knobs are usage errors).
std::expected<SettingsDelta, TuneError> settings_from_args(const GameManifest& m, const Args& a);

// ---- statistical power (paired sign-flip test + Holm, vi/tune/stats.h) ------------------------------------------
// With n paired blocks the smallest two-sided sign-flip p is 2 / 2^n; Holm multiplies the smallest p by the number of
// candidates m. A sweep can therefore declare any difference only if m * 2^(1-n) <= alpha: 6 blocks suffice for one
// candidate, 7 for 2-3 candidates, 8 for up to 6.
inline constexpr uint32_t kMinBlocks = 6;  // design (i): 5 blocks can never go below p = 0.0625
inline constexpr double kAlpha = 0.05;
struct Power {
  uint32_t blocks = 0, candidates = 0, required_blocks = 0;
  double min_sign_flip_p = 1, min_holm_p = 1;
  bool can_reach_alpha = false;
  std::string status() const;  // "ok", "insufficient power" or "no comparison"
  json::Value to_json() const;
  std::string describe() const;
};
uint32_t required_blocks(uint32_t candidates, double alpha = kAlpha);
Power power_of(uint32_t blocks, uint32_t candidates, double alpha = kAlpha);
// Candidates that reach the paired evaluation: every non-baseline configuration, or the halving survivors.
uint32_t paired_candidates(const SweepPlan& plan);

// ---- commands -----------------------------------------------------------------------------------------------------
int cmd_doctor(Context& ctx, std::span<const std::string> args);
int cmd_games(Context& ctx, std::span<const std::string> args);
int cmd_plan(Context& ctx, std::span<const std::string> args);
int cmd_run(Context& ctx, std::span<const std::string> args);
int cmd_sweep(Context& ctx, std::span<const std::string> args);
int cmd_report(Context& ctx, std::span<const std::string> args);
int cmd_recover(Context& ctx, std::span<const std::string> args);
int cmd_learn(Context& ctx, std::span<const std::string> args);

}  // namespace vi::tune::cli
