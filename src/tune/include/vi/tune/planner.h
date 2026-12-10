#pragma once
// Sweep planner (docs/PHASE1_DESIGN.md "tune_core" (i), (j)).
//
//   ofat     the baseline plus one configuration per (knob, value != baseline value)
//   grid     the cartesian product of the axes (refused above grid_cap configurations)
//   halving  screening: 1 run per configuration in random order (unpaired: no inference), keep the top third of the
//            candidates by the objective, then the full paired evaluation of the baseline + survivors
// Paired evaluation: `reps` (default 6) interleaved randomized blocks; every block runs every configuration once in
// a random order (stats::random_permutation over std::mt19937_64(seed)), so candidate and baseline are paired by block.
// The budget is in minutes: a plan whose estimated time exceeds it is refused (halving shrinks the survivor set to fit).
// Plans are deterministic for a seed.
//
// Resumable sweeps: runs/<sweep>/sweep_journal.jsonl (append-only JSON Lines; a torn last line is ignored):
//   {"event":"plan", "plan":{...}}                  first line
//   {"event":"run", "index":i, "result":{...}}      one per finished run (the run summary)
//   {"event":"final_plan", "runs":[...]}            halving: the paired runs chosen after screening
// Resume continues at the first planned run without a "run" event; it first requires a clean undo journal.
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vi/core/json.h"
#include "vi/tune/error.h"
#include "vi/tune/interfaces.h"
#include "vi/tune/manifest.h"

namespace vi::tune {

// The exact sign-flip test enumerates all 2^n sign assignments and accepts at most 24 pairs (stats::sign_flip_p), so a
// plan never has more paired blocks than that: a larger `reps` would only fail when the report is built, after the runs.
inline constexpr uint32_t kMaxReps = 24;

enum class PlanKind : uint8_t { Grid, Ofat, Halving };
const char* to_string(PlanKind k);  // "grid", "ofat", "halving"
std::optional<PlanKind> plan_kind_from_string(std::string_view s);

struct KnobAxis {
  std::string knob;
  std::vector<json::Value> values;
};

struct ConfigSpec {
  std::string id;  // "c00" = baseline, then "c01", ... in generation order
  SettingsDelta delta;
  bool baseline = false;
  json::Value to_json() const;
};

struct PlannedRun {
  uint32_t index = 0;
  std::string phase;  // "null" (noise floor), "screen", "paired"
  uint32_t block = 0;
  std::string config_id;
  json::Value to_json() const;
};

struct PlanRequest {
  PlanKind kind = PlanKind::Ofat;
  std::vector<KnobAxis> axes;
  SettingsDelta baseline;      // the baseline value of every axis knob (the current settings)
  uint32_t reps = 6;
  uint64_t seed = 1;
  double budget_min = 120;
  double minutes_per_run = 1;  // estimate incl. launch, warmup and cooldown
  uint32_t grid_cap = 64;
  bool null_run = false;       // prepend one null-workload run (noise floor)
};

struct SweepPlan {
  PlanKind kind = PlanKind::Ofat;
  uint64_t seed = 1;
  uint32_t reps = 6;
  double budget_min = 0;
  double minutes_per_run = 0;
  std::vector<ConfigSpec> configs;
  std::vector<PlannedRun> runs;  // halving: null + screening runs until final_plan is appended
  bool awaiting_final = false;   // halving before screening results
  double estimated_minutes() const;
  const ConfigSpec* find_config(std::string_view id) const;
  json::Value to_json() const;
  static std::expected<SweepPlan, std::string> from_json(const json::Value& v);
};

std::expected<SweepPlan, TuneError> make_plan(const PlanRequest& req);

// Halving phase 2. `screen` = (config id, oriented objective; NaN = invalid run). Survivors: the top third
// (ceil(k / 3), at least 1) of the non-baseline candidates with a defined objective, shrunk to fit the remaining
// budget. Appends the paired runs to plan.runs (indices continue) and returns them.
std::expected<std::vector<PlannedRun>, TuneError> halving_final(SweepPlan& plan,
                                                                const std::vector<std::pair<std::string, double>>& screen);

// Paired blocks over `config_ids` starting at run index `first_index`.
std::vector<PlannedRun> paired_blocks(const std::vector<std::string>& config_ids, uint32_t reps, uint64_t seed,
                                      uint32_t first_index, uint64_t stream);

// ---- sweep journal ----------------------------------------------------------------------------------------------
inline constexpr std::string_view kSweepJournalName = "sweep_journal.jsonl";

struct SweepJournalState {
  std::optional<SweepPlan> plan;
  std::vector<json::Value> results;  // "run" events in file order (result objects)
  std::vector<uint32_t> done;        // indices with a "run" event
  bool torn_tail = false;
  std::optional<uint32_t> next_run(const SweepPlan& p) const;  // first planned index not done
};

std::expected<SweepJournalState, std::string> read_sweep_journal(IFileSystem& fs, const std::filesystem::path& sweep_dir);
// Appends one line (read + atomic rewrite through IFileSystem: the journal is small and the rewrite is crash-safe).
std::expected<void, std::string> append_sweep_journal(IFileSystem& fs, const std::filesystem::path& sweep_dir,
                                                      const json::Value& event);

}  // namespace vi::tune
