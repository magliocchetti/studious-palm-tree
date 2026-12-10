#pragma once
// Sweep runner: plan -> (null run) -> runs with cooldown -> report, resumable from runs/<sweep>/sweep_journal.jsonl
// (docs/PHASE1_DESIGN.md "tune_core" (i), (j)).
//
// Cooldown between runs: until the 10 s mean EMI PKG power is at most the idle baseline + 1 W, or 120 s at most; the
// next run then starts with its calibration kernel (orchestrator step 5). The idle baseline is measured once per
// invocation before the first run. A run that fails hard (settings locked, launch refused) stops the sweep with that
// error; the sweep stays resumable. stop_requested() (Ctrl+C in the CLI) stops between runs.
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "vi/tune/adapter.h"
#include "vi/tune/gates.h"
#include "vi/tune/orchestrator.h"
#include "vi/tune/planner.h"
#include "vi/tune/report.h"

namespace vi::tune {

struct SweepSpec {
  std::filesystem::path sweep_dir;  // runs/<sweep>
  PlanRequest plan;                 // axes, reps, seed, budget (baseline values: filled from the settings when empty)
  RunSpec base;                     // launch mode, warmup, measure, capture, process knobs, opt-in shaping / power
  Objective objective = Objective::Smoothness;
  std::optional<double> latency_limit_ms;
  ReproInfo repro;
  GateConfig gates;
  double idle_baseline_s = 10;
  double cooldown_window_s = 10;
  double cooldown_margin_w = 1.0;
};

struct SweepOutcome {
  Report report;
  uint32_t runs_executed = 0;  // in this invocation
  bool stopped = false;        // stop_requested() ended it early (resumable)
  bool complete = false;       // every planned run is done
};

class SweepRunner {
 public:
  SweepRunner(Services& services, GameAdapter& adapter);
  std::function<bool()> stop_requested;
  std::function<void(std::string_view)> progress;

  std::expected<SweepOutcome, TuneError> run(const SweepSpec& spec, bool resume);

 private:
  Services& s_;
  GameAdapter& adapter_;
};

// The optimizer's answer (design (j)): the best valid configuration of a report, its evidence, and the WritePlan that
// `--apply` would execute (planning reads only; applying goes through the journaled SettingsTxn). Process knobs are
// per-run and are returned, not applied.
struct OptimizerResult {
  std::string config_id;
  SettingsDelta settings;
  ProcKnobs proc_knobs;
  json::Value evidence;  // the paired comparison (null for the baseline)
  WritePlan write_plan;
};
std::expected<OptimizerResult, TuneError> optimizer_result(GameAdapter& adapter, const Report& report,
                                                          const ProcKnobs& base_proc = {});

// Regenerates the report of a sweep directory from its journal alone (`vi_tune report <dir>`).
std::expected<Report, TuneError> report_from_journal(IFileSystem& fs, const std::filesystem::path& sweep_dir,
                                                     const std::string& game, Objective objective,
                                                     std::optional<double> latency_limit_ms, const ReproInfo& repro);

}  // namespace vi::tune
