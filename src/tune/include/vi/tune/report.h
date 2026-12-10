#pragma once
// Sweep reports (docs/PHASE1_DESIGN.md "tune_core" (i), (j), (k)): report.json (schema v1, canonical: sorted keys,
// shortest round-trip doubles), report.md and results.csv, regenerated deterministically from the sweep journal.
//
// Inference: the RUN is the unit. Each candidate is compared with the baseline over the paired blocks where both runs
// are valid: exact sign-flip p, Hodges-Lehmann shift + exact interval (vi/tune/stats.h), Holm across candidates;
// candidates that are not significantly better or worse are grouped as "indistinguishable". Screening runs (halving
// phase 1) are unpaired and get no inference. Drift: Spearman rho of the residuals (objective minus its configuration
// mean) and of the calibration kernel time against run order; |rho| > 0.5 is flagged. The null-workload run sets the
// noise floor. Reproducibility block: git commit, PresentMon commit, driver, OS build, environment hash, seed, the
// (still unmeasured) capture/telemetry overheads and the RAPL PP1 vs IGCL disagreement note.
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/tune/interfaces.h"
#include "vi/tune/planner.h"
#include "vi/tune/scoring.h"
#include "vi/tune/stats.h"

namespace vi::tune {

// 2-space indentation, object keys in byte order, shortest round-trip doubles, trailing newline.
std::string dump_canonical(const json::Value& v);

struct ReproInfo {
  std::string git_commit;
  std::string presentmon_commit;
  std::string driver;
  std::string os_build;
  std::string environment_hash;
  uint64_t seed = 0;
  json::Value to_json() const;
};

struct ReportInput {
  std::string game;
  SweepPlan plan;
  std::vector<json::Value> results;  // run summaries (any order)
  Objective objective = Objective::Smoothness;
  std::optional<double> latency_limit_ms;  // DisplayLatency p99 constraint (FG / frame-latency sweeps)
  ReproInfo repro;
  double alpha = 0.05;
  stats::CiPolicy ci_policy = stats::CiPolicy::LargestAtMost;
};

struct Report {
  json::Value json;
  std::string markdown;
  std::string results_csv;
  bool all_invalid = false;
  std::string best_config;  // config id ("" when no valid run)
};

Report build_report(const ReportInput& in);
// report.json, report.md, results.csv in `dir`.
std::expected<void, std::string> write_report(IFileSystem& fs, const std::filesystem::path& dir, const Report& r);

}  // namespace vi::tune
