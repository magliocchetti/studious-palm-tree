// Sweep runner (see vi/tune/sweep.h).
#include "vi/tune/sweep.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace vi::tune {

using json::Value;

SweepRunner::SweepRunner(Services& services, GameAdapter& adapter) : s_(services), adapter_(adapter) {}

namespace {

std::optional<double> foreign_of(const Value& result) {
  const Value* f = result.find("foreign_cpu_s");
  if (!f || !f->is_number()) return std::nullopt;
  return f->as_double();
}

double oriented_of(const Value& result, Objective o) {
  const Value* v = result.find("valid");
  if (!v || v->as_bool() != std::optional<bool>(true)) return std::numeric_limits<double>::quiet_NaN();
  const Value* s = result.find("score");
  if (!s) return std::numeric_limits<double>::quiet_NaN();
  const ObjectiveValue ov = objective_value(*s, o);
  return ov.defined ? ov.oriented : std::numeric_limits<double>::quiet_NaN();
}

}  // namespace

std::expected<SweepOutcome, TuneError> SweepRunner::run(const SweepSpec& spec, bool resume) {
  if (!s_.journal) return std::unexpected(make_error(ExitCode::failure, "no undo journal"));
  if (s_.journal->has_pending())
    return std::unexpected(make_error(ExitCode::pending_journal,
                                      "the undo journal has unrestored entries: run `vi_tune recover` before sweeping"));
  IFileSystem& fs = *s_.fs;
  if (auto d = fs.create_directories(spec.sweep_dir); !d)
    return std::unexpected(make_error(ExitCode::failure, "cannot create the sweep directory: " + d.error()));
  auto state = read_sweep_journal(fs, spec.sweep_dir);
  if (!state) return std::unexpected(make_error(ExitCode::failure, state.error()));
  const GameManifest& m = adapter_.manifest();

  SweepPlan plan;
  if (resume) {
    if (!state->plan) return std::unexpected(make_error(ExitCode::usage, "nothing to resume: the sweep directory has no plan"));
    plan = *state->plan;
  } else {
    if (state->plan)
      return std::unexpected(make_error(ExitCode::usage, "the sweep directory already holds a sweep: resume it or use a new one"));
    PlanRequest req = spec.plan;
    req.null_run = !m.benchmark.null_workload.is_null();
    if (req.baseline.empty()) {
      const auto readings = adapter_.read_settings();
      const Value base_proc = spec.base.proc_knobs.to_json();
      for (const KnobAxis& a : req.axes) {
        if (is_proc_knob(a.knob)) {
          // A process knob's baseline is the base run spec's value (there is no "current" value to read).
          const Value* v = base_proc.find(a.knob.substr(kProcKnobPrefix.size()));
          if (!v)
            return std::unexpected(make_error(ExitCode::usage, "no baseline for process knob '" + a.knob +
                                                                   "': set it in the base run spec"));
          req.baseline.emplace_back(a.knob, v->clone());
          continue;
        }
        const auto it = std::find_if(readings.begin(), readings.end(), [&](const KnobReading& r) { return r.knob == a.knob; });
        if (it != readings.end() && !it->value.is_null()) req.baseline.emplace_back(a.knob, it->value.clone());
        else if (const Knob* k = m.find_knob(a.knob); k && !k->default_value.is_null())
          req.baseline.emplace_back(a.knob, k->default_value.clone());
        else
          return std::unexpected(make_error(ExitCode::usage, "no current or default value for knob '" + a.knob + "'"));
      }
    }
    for (const KnobAxis& a : req.axes) {
      SettingsDelta d;
      for (const Value& v : a.values) d.emplace_back(a.knob, v.clone());
      auto split = split_delta(d, spec.base.proc_knobs);
      if (!split) return std::unexpected(make_error(ExitCode::usage, split.error()));
      if (auto vd = validate_delta(m, split->first); !vd) return std::unexpected(vd.error());
    }
    auto p = make_plan(req);
    if (!p) return std::unexpected(p.error());
    plan = std::move(*p);
    Value ev = Value::object();
    ev["event"] = "plan";
    ev["plan"] = plan.to_json();
    if (auto a = append_sweep_journal(fs, spec.sweep_dir, ev); !a)
      return std::unexpected(make_error(ExitCode::failure, "cannot write the sweep journal: " + a.error()));
    state->plan = plan;
  }

  Orchestrator orch(s_, adapter_);
  auto pre = orch.preflight(spec.base);
  if (!pre) return std::unexpected(pre.error());
  for (const std::string& w : pre->warnings)
    if (progress) progress("warning: " + w);
  const double idle_w = s_.telemetry->measure_pkg_w(spec.idle_baseline_s);

  std::optional<double> null_foreign;
  for (const Value& r : state->results)
    if (const Value* ph = r.find("phase"); ph && ph->as_string() && *ph->as_string() == "null") null_foreign = foreign_of(r);

  SweepOutcome out;
  while (true) {
    auto next = state->next_run(plan);
    if (!next) {
      if (plan.kind == PlanKind::Halving && plan.awaiting_final) {
        std::vector<std::pair<std::string, double>> screen;
        for (const Value& r : state->results) {
          const Value* ph = r.find("phase");
          const Value* ci = r.find("config_id");
          if (ph && ph->as_string() && *ph->as_string() == "screen" && ci && ci->as_string())
            screen.emplace_back(*ci->as_string(), oriented_of(r, spec.objective));
        }
        auto fin = halving_final(plan, screen);
        if (!fin) return std::unexpected(fin.error());
        Value ev = Value::object();
        ev["event"] = "final_plan";
        Value runs = Value::array();
        for (const PlannedRun& r : *fin) runs.push(r.to_json());
        ev["runs"] = std::move(runs);
        if (auto a = append_sweep_journal(fs, spec.sweep_dir, ev); !a)
          return std::unexpected(make_error(ExitCode::failure, "cannot write the sweep journal: " + a.error()));
        state->plan = plan;
        continue;
      }
      out.complete = true;
      break;
    }
    if (stop_requested && stop_requested()) {
      out.stopped = true;
      break;
    }
    const auto pr_it = std::find_if(plan.runs.begin(), plan.runs.end(), [&](const PlannedRun& r) { return r.index == *next; });
    const PlannedRun pr = *pr_it;

    // Cooldown (not before the first run of this invocation).
    if (out.runs_executed > 0 && std::isfinite(idle_w)) {
      double waited = 0;
      while (waited < static_cast<double>(spec.base.cooldown_max_s)) {
        const double w = s_.telemetry->measure_pkg_w(spec.cooldown_window_s);
        waited += spec.cooldown_window_s;
        if (!std::isfinite(w) || w <= idle_w + spec.cooldown_margin_w) break;
      }
    }

    RunSpec rs = spec.base;
    rs.game = m.id;
    if (pr.phase == "null") {
      rs.settings_delta.clear();
      const json::Object* nw = m.benchmark.null_workload.as_object();
      if (!nw) return std::unexpected(make_error(ExitCode::manifest_invalid, "the plan has a null run but the manifest no null_workload"));
      for (const auto& [k, v] : *nw) rs.settings_delta.emplace_back(k, v.clone());
    } else {
      const ConfigSpec* c = plan.find_config(pr.config_id);
      if (!c) return std::unexpected(make_error(ExitCode::failure, "plan references unknown config " + pr.config_id));
      auto split = split_delta(c->delta, spec.base.proc_knobs);
      if (!split) return std::unexpected(make_error(ExitCode::usage, split.error()));
      rs.settings_delta = std::move(split->first);
      rs.proc_knobs = std::move(split->second);
    }
    rs.fg_requested = frame_generation_requested(rs.settings_delta);
    RunContext rc;
    rc.index = pr.index;
    rc.block = pr.block;
    rc.phase = pr.phase;
    rc.config_id = pr.config_id;
    rc.run_dir = spec.sweep_dir / run_dir_name(pr.index);
    rc.capture_mode = pre->capture_mode;
    rc.env_at_sweep_start = pre->env;
    rc.null_foreign_cpu_s = null_foreign;
    rc.gates = spec.gates;
    auto summary = orch.run_once(rs, rc);
    if (!summary) return std::unexpected(summary.error());
    Value ev = Value::object();
    ev["event"] = "run";
    ev["index"] = pr.index;
    ev["result"] = summary->clone();
    if (auto a = append_sweep_journal(fs, spec.sweep_dir, ev); !a)
      return std::unexpected(make_error(ExitCode::failure, "cannot write the sweep journal: " + a.error()));
    state->done.push_back(pr.index);
    state->results.push_back(std::move(*summary));
    if (pr.phase == "null") null_foreign = foreign_of(state->results.back());
    ++out.runs_executed;
    if (progress) {
      size_t remaining = 0;
      for (const PlannedRun& r : plan.runs)
        if (std::find(state->done.begin(), state->done.end(), r.index) == state->done.end()) ++remaining;
      std::ostringstream os;
      os << "run " << pr.index << " (" << pr.phase << " " << pr.config_id << ") done; " << remaining
         << " planned run(s) left, ETA " << static_cast<int>(std::ceil(static_cast<double>(remaining) * plan.minutes_per_run))
         << " min of the " << static_cast<int>(plan.budget_min) << " min budget";
      progress(os.str());
    }
  }

  ReportInput ri;
  ri.game = m.id;
  ri.plan = plan;
  ri.results = state->results;
  ri.objective = spec.objective;
  ri.latency_limit_ms = spec.latency_limit_ms;
  ri.repro = spec.repro;
  ri.repro.seed = plan.seed;
  out.report = build_report(ri);
  if (auto w = write_report(fs, spec.sweep_dir, out.report); !w)
    return std::unexpected(make_error(ExitCode::failure, "cannot write the report: " + w.error()));
  return out;
}

std::expected<OptimizerResult, TuneError> optimizer_result(GameAdapter& adapter, const Report& report,
                                                          const ProcKnobs& base_proc) {
  if (report.best_config.empty())
    return std::unexpected(make_error(ExitCode::all_runs_invalid, "no valid configuration: nothing to apply"));
  const Value* best = report.json.find("best");
  const Value* delta = best ? best->find("delta") : nullptr;
  if (!delta || !delta->as_array()) return std::unexpected(make_error(ExitCode::failure, "report has no best delta"));
  SettingsDelta d;
  for (const Value& e : *delta->as_array()) {
    const json::Array* pair = e.as_array();
    if (!pair || pair->size() != 2 || !(*pair)[0].as_string())
      return std::unexpected(make_error(ExitCode::failure, "malformed best delta"));
    d.emplace_back(*(*pair)[0].as_string(), (*pair)[1].clone());
  }
  auto split = split_delta(d, base_proc);
  if (!split) return std::unexpected(make_error(ExitCode::usage, split.error()));
  OptimizerResult r;
  r.config_id = report.best_config;
  r.settings = split->first;
  r.proc_knobs = split->second;
  if (best->find("evidence")) r.evidence = best->find("evidence")->clone();
  auto plan = adapter.plan(r.settings);  // read-only: applying it goes through the journaled SettingsTxn
  if (!plan) return std::unexpected(plan.error());
  r.write_plan = std::move(*plan);
  return r;
}

std::expected<Report, TuneError> report_from_journal(IFileSystem& fs, const std::filesystem::path& sweep_dir,
                                                     const std::string& game, Objective objective,
                                                     std::optional<double> latency_limit_ms, const ReproInfo& repro) {
  auto state = read_sweep_journal(fs, sweep_dir);
  if (!state) return std::unexpected(make_error(ExitCode::failure, state.error()));
  if (!state->plan) return std::unexpected(make_error(ExitCode::usage, "the sweep directory has no plan"));
  ReportInput ri;
  ri.game = game;
  ri.plan = *state->plan;
  ri.results = state->results;
  ri.objective = objective;
  ri.latency_limit_ms = latency_limit_ms;
  ri.repro = repro;
  ri.repro.seed = state->plan->seed;
  return build_report(ri);
}

}  // namespace vi::tune
