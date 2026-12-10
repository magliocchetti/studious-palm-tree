// Sweep report builder (see vi/tune/report.h).
#include "vi/tune/report.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <sstream>

#include "vi/core/csv.h"

namespace vi::tune {

using json::Value;

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

Value num(double d) { return std::isfinite(d) ? Value(d) : Value(); }

double get_num(const Value& v, std::initializer_list<std::string_view> path) {
  const Value* cur = &v;
  for (std::string_view p : path) {
    cur = cur->find(p);
    if (!cur) return kNaN;
  }
  const auto d = cur->is_number() ? cur->as_double() : std::nullopt;
  return d ? *d : kNaN;
}

std::string get_str(const Value& v, std::string_view key) {
  const Value* x = v.find(key);
  return x && x->as_string() ? *x->as_string() : std::string();
}

uint32_t get_u32(const Value& v, std::string_view key) {
  const Value* x = v.find(key);
  return x && x->as_uint64() ? static_cast<uint32_t>(*x->as_uint64()) : 0u;
}

bool get_bool(const Value& v, std::string_view key) {
  const Value* x = v.find(key);
  return x && x->as_bool() == std::optional<bool>(true);
}

double median(std::vector<double> v) {
  v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return !std::isfinite(x); }), v.end());
  return stats::median(std::move(v));
}

std::string fmt(double v, int prec = 4) {
  if (!std::isfinite(v)) return "n/a";
  std::ostringstream os;
  os.setf(std::ios::fixed);
  os.precision(prec);
  os << v;
  return os.str();
}

struct RunView {
  const Value* r = nullptr;
  uint32_t index = 0, block = 0;
  std::string phase, config_id;
  bool valid = false;
  ObjectiveValue obj;
};

}  // namespace

std::string dump_canonical(const Value& v) {
  json::DumpOptions o;
  o.indent = 2;
  o.round_trip_doubles = true;
  o.sort_keys = true;
  return v.dump(o) + "\n";
}

Value ReproInfo::to_json() const {
  Value o = Value::object();
  o["git_commit"] = git_commit;
  o["presentmon_commit"] = presentmon_commit;
  o["driver"] = driver;
  o["os_build"] = os_build;
  o["environment_hash"] = environment_hash;
  o["seed"] = seed;
  o["measured_overheads"] = "unmeasured until the campaign measures them (capture: M2, telemetry: M3)";
  Value notes = Value::array();
  notes.push(
      "RAPL PP1 and IGCL GPU energy disagree at near-idle (research); neither is reported as GPU power until the "
      "campaign cross-validates them under load (M6)");
  notes.push("barrier correctness of the stand-in is UNVERIFIED until the D3D12 debug layer is available (OA-5)");
  o["notes"] = std::move(notes);
  return o;
}

Report build_report(const ReportInput& in) {
  Report rep;
  std::vector<RunView> runs;
  for (const Value& r : in.results) {
    RunView v;
    v.r = &r;
    v.index = get_u32(r, "index");
    v.block = get_u32(r, "block");
    v.phase = get_str(r, "phase");
    v.config_id = get_str(r, "config_id");
    v.valid = get_bool(r, "valid");
    if (const Value* s = r.find("score")) v.obj = objective_value(*s, in.objective);
    runs.push_back(std::move(v));
  }
  std::sort(runs.begin(), runs.end(), [](const RunView& a, const RunView& b) { return a.index < b.index; });

  std::string baseline_id;
  for (const ConfigSpec& c : in.plan.configs)
    if (c.baseline) baseline_id = c.id;

  // ---- per-config descriptive statistics (every phase except the null run) ----
  struct ConfigAgg {
    std::vector<double> oriented, raw, tie, latency_p99;
    std::vector<std::vector<double>> quantiles;
    uint32_t runs = 0, valid = 0;
  };
  std::map<std::string, ConfigAgg> agg;
  for (const RunView& v : runs) {
    if (v.phase == "null") continue;
    ConfigAgg& a = agg[v.config_id];
    ++a.runs;
    if (!v.valid) continue;
    ++a.valid;
    if (v.obj.defined) {
      a.oriented.push_back(v.obj.oriented);
      a.raw.push_back(v.obj.raw);
    }
    a.tie.push_back(v.obj.tie_break);
    if (const Value* s = v.r->find("score")) {
      a.latency_p99.push_back(get_num(*s, {"display", "latency_p99_ms"}));
      std::vector<double> q;
      if (const Value* qa = s->find("app_quantiles_ms"); qa && qa->as_array())
        for (const Value& x : *qa->as_array()) q.push_back(x.as_double().value_or(kNaN));
      if (!q.empty()) a.quantiles.push_back(std::move(q));
    }
  }

  // ---- paired comparisons vs the baseline ----
  std::vector<stats::Comparison> comps;
  {
    std::map<uint32_t, double> base_by_block;
    for (const RunView& v : runs)
      if (v.phase == "paired" && v.config_id == baseline_id && v.valid && v.obj.defined) base_by_block[v.block] = v.obj.oriented;
    std::set<std::string> candidates;
    for (const RunView& v : runs)
      if (v.phase == "paired" && v.config_id != baseline_id) candidates.insert(v.config_id);
    for (const ConfigSpec& c : in.plan.configs) {
      if (c.baseline || !candidates.contains(c.id)) continue;
      std::vector<double> diffs;
      for (const RunView& v : runs) {
        if (v.phase != "paired" || v.config_id != c.id || !v.valid || !v.obj.defined) continue;
        auto it = base_by_block.find(v.block);
        if (it != base_by_block.end()) diffs.push_back(v.obj.oriented - it->second);
      }
      stats::Comparison cmp;
      cmp.config_id = c.id;
      cmp.pairs = static_cast<uint32_t>(diffs.size());
      cmp.sign_flip_p = stats::sign_flip_p(diffs);
      cmp.hl = stats::hodges_lehmann(diffs, 0.95, in.ci_policy);
      comps.push_back(std::move(cmp));
    }
    std::vector<double> ps;
    for (const stats::Comparison& c : comps) ps.push_back(c.sign_flip_p);
    const stats::HolmResult h = stats::holm(ps, in.alpha);
    for (size_t i = 0; i < comps.size(); ++i) {
      stats::Comparison& c = comps[i];
      c.holm_p = h.adjusted[i];
      c.significant = c.pairs >= 2 && h.reject[i];
      if (c.pairs < 2) c.verdict = "insufficient";
      else if (c.significant && c.hl.shift > 0) c.verdict = "better";
      else if (c.significant && c.hl.shift < 0) c.verdict = "worse";
      else c.verdict = "indistinguishable";
    }
  }

  // ---- ranking + best ----
  struct Rank {
    std::string id;
    double med = kNaN, tie = kNaN;
  };
  std::vector<Rank> ranking;
  for (const ConfigSpec& c : in.plan.configs) {
    auto it = agg.find(c.id);
    if (it == agg.end()) continue;
    ranking.push_back({c.id, median(it->second.oriented), median(it->second.tie)});
  }
  std::sort(ranking.begin(), ranking.end(), [](const Rank& a, const Rank& b) {
    const bool fa = std::isfinite(a.med), fb = std::isfinite(b.med);
    if (fa != fb) return fa;
    if (fa && a.med != b.med) return a.med > b.med;
    const bool ta = std::isfinite(a.tie), tb = std::isfinite(b.tie);
    if (ta && tb && a.tie != b.tie) return a.tie < b.tie;
    return a.id < b.id;
  });
  auto latency_ok = [&](const std::string& id) -> std::optional<bool> {
    if (!in.latency_limit_ms) return true;
    auto it = agg.find(id);
    if (it == agg.end()) return std::nullopt;
    const double p99 = median(it->second.latency_p99);
    if (!std::isfinite(p99)) return std::nullopt;
    return p99 <= *in.latency_limit_ms;
  };
  std::string best = baseline_id;
  std::string best_reason = "no candidate is significantly better than the baseline";
  {
    const stats::Comparison* top = nullptr;
    for (const stats::Comparison& c : comps) {
      if (c.verdict != "better") continue;
      if (latency_ok(c.config_id) != std::optional<bool>(true)) continue;
      if (!top || c.hl.shift > top->hl.shift || (c.hl.shift == top->hl.shift && c.config_id < top->config_id)) top = &c;
    }
    if (top) {
      best = top->config_id;
      best_reason = "significantly better than the baseline (Holm-adjusted p " + fmt(top->holm_p) + ")";
    }
  }
  size_t valid_runs = 0, measured_runs = 0;
  for (const RunView& v : runs) {
    if (v.phase == "null") continue;
    ++measured_runs;
    if (v.valid) ++valid_runs;
  }
  rep.all_invalid = measured_runs > 0 && valid_runs == 0;
  if (rep.all_invalid) {
    best.clear();
    best_reason = "every run is invalid";
  }
  rep.best_config = best;

  // ---- drift ----
  std::vector<double> order, resid, cal_order, cal_ns;
  std::map<std::string, double> mean_by_cfg;
  for (const auto& [id, a] : agg) {
    double s = 0;
    for (double x : a.oriented) s += x;
    mean_by_cfg[id] = a.oriented.empty() ? kNaN : s / static_cast<double>(a.oriented.size());
  }
  for (const RunView& v : runs) {
    if (v.phase == "null" || !v.valid) continue;
    if (v.obj.defined && std::isfinite(mean_by_cfg[v.config_id])) {
      order.push_back(static_cast<double>(v.index));
      resid.push_back(v.obj.oriented - mean_by_cfg[v.config_id]);
    }
    const double ns = get_num(*v.r, {"calibration", "ns"});
    if (std::isfinite(ns) && ns > 0) {
      cal_order.push_back(static_cast<double>(v.index));
      cal_ns.push_back(ns);
    }
  }
  const double rho_res = stats::spearman_rho(order, resid);
  const double rho_cal = stats::spearman_rho(cal_order, cal_ns);

  // ---- JSON ----
  Value root = Value::object();
  root["schema"] = 1;
  root["tool"] = "vi_tune";
  root["game"] = in.game;
  root["objective"] = to_string(in.objective);
  root["latency_limit_ms"] = in.latency_limit_ms ? Value(*in.latency_limit_ms) : Value();
  root["alpha"] = in.alpha;
  root["ci_policy"] = in.ci_policy == stats::CiPolicy::LargestAtMost ? "largest_at_most_0.95" : "smallest_at_least_0.95";
  root["plan"] = in.plan.to_json();
  Value configs = Value::array();
  for (const ConfigSpec& c : in.plan.configs) {
    Value cj = c.to_json();
    auto it = agg.find(c.id);
    const ConfigAgg empty;
    const ConfigAgg& a = it == agg.end() ? empty : it->second;
    cj["runs"] = a.runs;
    cj["valid_runs"] = a.valid;
    cj["objective_median"] = num(median(a.raw));
    cj["tie_break_median"] = num(median(a.tie));
    cj["display_latency_p99_median_ms"] = num(median(a.latency_p99));
    configs.push(std::move(cj));
  }
  root["configs"] = std::move(configs);
  Value runs_j = Value::array();
  for (const RunView& v : runs) {
    Value e = Value::object();
    e["index"] = v.index;
    e["phase"] = v.phase;
    e["block"] = v.block;
    e["config_id"] = v.config_id;
    e["run_dir"] = get_str(*v.r, "run_dir");
    e["valid"] = v.valid;
    e["gates"] = v.r->find("gates") ? v.r->find("gates")->clone() : Value();
    e["objective"] = num(v.obj.raw);
    e["objective_defined"] = v.obj.defined;
    if (!v.obj.defined) e["objective_reason"] = v.obj.reason;
    e["capture_source"] = get_str(*v.r, "capture_source");
    e["calibration_ns"] = num(get_num(*v.r, {"calibration", "ns"}));
    e["calibration_pkg_j"] = num(get_num(*v.r, {"calibration", "pkg_j"}));
    e["foreign_cpu_s"] = num(get_num(*v.r, {"foreign_cpu_s"}));
    if (const Value* s = v.r->find("score")) {
      Value m = Value::object();
      m["app_avg_fps"] = num(get_num(*s, {"app", "avg_fps"}));
      m["app_p99_ms"] = num(get_num(*s, {"app", "p99_ms"}));
      m["app_low_1pct"] = s->find("app") && s->find("app")->find("low_1pct") ? s->find("app")->find("low_1pct")->clone() : Value();
      m["display_hitch_rate"] = num(get_num(*s, {"display", "hitch_rate"}));
      m["display_latency_p99_ms"] = num(get_num(*s, {"display", "latency_p99_ms"}));
      m["bound_class"] = s->find("bound") ? Value(get_str(*s->find("bound"), "class")) : Value();
      m["pkg_avg_w"] = num(get_num(*s, {"pkg_avg_w"}));
      m["joules_per_app_frame"] = num(get_num(*s, {"joules_per_app_frame"}));
      e["metrics"] = std::move(m);
    }
    runs_j.push(std::move(e));
  }
  root["runs"] = std::move(runs_j);
  Value comps_j = Value::array();
  Value indist = Value::array();
  for (const stats::Comparison& c : comps) {
    comps_j.push(stats::to_json(c));
    if (c.verdict == "indistinguishable") indist.push(c.config_id);
  }
  root["comparisons"] = std::move(comps_j);
  root["indistinguishable"] = std::move(indist);
  {
    // With n paired blocks the smallest sign-flip p is 2 / 2^n; Holm multiplies the smallest p by the number of
    // candidates, so small sweeps can be unable to reach alpha at all (design risk "statistical power").
    const double n = static_cast<double>(in.plan.reps);
    const double m = static_cast<double>(comps.size());
    const double min_p = 2.0 / std::ldexp(1.0, static_cast<int>(n));
    Value pw = Value::object();
    pw["blocks"] = in.plan.reps;
    pw["candidates"] = static_cast<uint64_t>(comps.size());
    pw["min_sign_flip_p"] = min_p;
    pw["min_holm_p"] = comps.empty() ? Value() : Value(std::min(1.0, m * min_p));
    pw["can_reach_alpha"] = comps.empty() ? false : (m * min_p <= in.alpha);
    root["power"] = std::move(pw);
  }
  Value rank_j = Value::array();
  for (const Rank& r : ranking) {
    Value e = Value::object();
    e["config_id"] = r.id;
    e["median_oriented_objective"] = num(r.med);
    e["median_tie_break"] = num(r.tie);
    rank_j.push(std::move(e));
  }
  root["ranking"] = std::move(rank_j);
  Value best_j = Value::object();
  best_j["config_id"] = best;
  best_j["reason"] = best_reason;
  if (const ConfigSpec* c = in.plan.find_config(best)) best_j["delta"] = c->to_json()["delta"].clone();
  for (const stats::Comparison& c : comps)
    if (c.config_id == best) best_j["evidence"] = stats::to_json(c);
  root["best"] = std::move(best_j);
  Value drift = Value::object();
  drift["rho_residuals"] = num(rho_res);
  drift["rho_calibration"] = num(rho_cal);
  drift["flagged"] = (std::isfinite(rho_res) && std::fabs(rho_res) > 0.5) || (std::isfinite(rho_cal) && std::fabs(rho_cal) > 0.5);
  root["drift"] = std::move(drift);
  Value noise = Value();
  for (const RunView& v : runs) {
    if (v.phase != "null") continue;
    noise = Value::object();
    noise["valid"] = v.valid;
    noise["foreign_cpu_s"] = num(get_num(*v.r, {"foreign_cpu_s"}));
    if (const Value* s = v.r->find("score")) {
      noise["app_p99_ms"] = num(get_num(*s, {"app", "p99_ms"}));
      noise["display_hitch_rate"] = num(get_num(*s, {"display", "hitch_rate"}));
      noise["display_p99_ms"] = num(get_num(*s, {"display", "p99_ms"}));
    }
  }
  root["noise_floor"] = std::move(noise);
  Value cdf = Value::object();
  for (const auto& [id, a] : agg) {
    if (a.quantiles.empty()) continue;
    Value pts = Value::array();
    const size_t q = a.quantiles.front().size();
    for (size_t i = 0; i < q; ++i) {
      std::vector<double> col;
      for (const auto& qs : a.quantiles)
        if (i < qs.size()) col.push_back(qs[i]);
      Value p = Value::array();
      p.push(q > 1 ? static_cast<double>(i) / static_cast<double>(q - 1) : 0.0);
      p.push(num(median(col)));
      pts.push(std::move(p));
    }
    cdf[id] = std::move(pts);
  }
  root["frame_time_cdf"] = std::move(cdf);
  root["cdf_note"] = "app-cadence frame time (ms) per cumulative fraction: per-quantile median over the valid runs";
  {
    // The environment hash of the sweep: the caller's, or the one recorded by the first run (each run summary carries
    // its own; the environment gate flags any later change), so a regenerated report is byte-identical.
    ReproInfo repro = in.repro;
    if (repro.environment_hash.empty() && !runs.empty()) repro.environment_hash = get_str(*runs.front().r, "environment_hash");
    root["reproducibility"] = repro.to_json();
  }
  root["summary"] = Value::object();
  root["summary"]["runs"] = static_cast<uint64_t>(measured_runs);
  root["summary"]["valid_runs"] = static_cast<uint64_t>(valid_runs);
  root["summary"]["all_invalid"] = rep.all_invalid;
  rep.json = std::move(root);

  // ---- results.csv ----
  csv::Writer w({"index", "phase", "block", "config_id", "valid", "invalid_reasons", "tags", "objective",
                 "app_avg_fps", "app_low_1pct_fps", "app_p99_ms", "display_hitch_rate", "display_latency_p99_ms",
                 "pkg_avg_w", "joules_per_app_frame", "calibration_ns", "capture_source"});
  for (const RunView& v : runs) {
    std::string reasons, tags;
    if (const Value* g = v.r->find("gates")) {
      if (const Value* f = g->find("failures"); f && f->as_array())
        for (const Value& x : *f->as_array()) reasons += (reasons.empty() ? "" : "; ") + get_str(x, "gate");
      if (const Value* t = g->find("tags"); t && t->as_array())
        for (const Value& x : *t->as_array())
          if (x.as_string()) tags += (tags.empty() ? "" : ";") + *x.as_string();
    }
    const Value* s = v.r->find("score");
    const Value none;
    const Value& sc = s ? *s : none;
    w.add(static_cast<uint64_t>(v.index)).add(v.phase).add(static_cast<uint64_t>(v.block)).add(v.config_id).add(v.valid);
    w.add(reasons).add(tags).add(v.obj.raw).add(get_num(sc, {"app", "avg_fps"}));
    w.add(get_num(sc, {"app", "low_1pct", "fps"}));  // "insufficient" (a string) reads as NaN -> NA
    w.add(get_num(sc, {"app", "p99_ms"})).add(get_num(sc, {"display", "hitch_rate"}));
    w.add(get_num(sc, {"display", "latency_p99_ms"})).add(get_num(sc, {"pkg_avg_w"}));
    w.add(get_num(sc, {"joules_per_app_frame"})).add(get_num(*v.r, {"calibration", "ns"}));
    w.add(get_str(*v.r, "capture_source"));
    w.end_row();
  }
  rep.results_csv = w.str();

  // ---- report.md ----
  std::ostringstream md;
  md << "# vi_tune sweep report: " << in.game << "\n\n";
  md << "- objective: **" << to_string(in.objective) << "**";
  if (!rep.best_config.empty()) md << " - best configuration: **" << rep.best_config << "** (" << best_reason << ")";
  md << "\n- runs: " << measured_runs << " measured, " << valid_runs << " valid; plan " << to_string(in.plan.kind)
     << ", " << in.plan.reps << " paired blocks, seed " << in.plan.seed << "\n";
  if (!comps.empty() && static_cast<double>(comps.size()) * 2.0 / std::ldexp(1.0, static_cast<int>(in.plan.reps)) > in.alpha)
    md << "- NOTE: with " << in.plan.reps << " blocks and " << comps.size()
       << " candidates no comparison can reach the Holm-adjusted alpha; add blocks or candidates per sweep\n";
  md << "\n## Configurations\n\n| config | delta | runs | valid | median objective |\n|---|---|---|---|---|\n";
  for (const ConfigSpec& c : in.plan.configs) {
    std::string d;
    for (const auto& [k, v] : c.delta) d += (d.empty() ? "" : ", ") + k + "=" + v.dump(0);
    auto it = agg.find(c.id);
    md << "| " << c.id << (c.baseline ? " (baseline)" : "") << " | " << d << " | "
       << (it == agg.end() ? 0u : it->second.runs) << " | " << (it == agg.end() ? 0u : it->second.valid) << " | "
       << (it == agg.end() ? std::string("n/a") : fmt(median(it->second.raw))) << " |\n";
  }
  md << "\n## Paired comparisons vs the baseline\n\n| config | pairs | sign-flip p | Holm p | HL shift | interval "
        "(confidence) | verdict |\n|---|---|---|---|---|---|---|\n";
  for (const stats::Comparison& c : comps)
    md << "| " << c.config_id << " | " << c.pairs << " | " << fmt(c.sign_flip_p) << " | " << fmt(c.holm_p) << " | "
       << fmt(c.hl.shift) << " | [" << fmt(c.hl.lo) << ", " << fmt(c.hl.hi) << "] (" << fmt(100.0 * c.hl.confidence, 2)
       << " %) | " << c.verdict << " |\n";
  md << "\n## Runs\n\n| # | phase | block | config | valid | objective | reasons |\n|---|---|---|---|---|---|---|\n";
  for (const RunView& v : runs) {
    std::string reasons;
    if (const Value* g = v.r->find("gates"))
      if (const Value* f = g->find("failures"); f && f->as_array())
        for (const Value& x : *f->as_array()) reasons += (reasons.empty() ? "" : ", ") + get_str(x, "gate");
    md << "| " << v.index << " | " << v.phase << " | " << v.block << " | " << v.config_id << " | "
       << (v.valid ? "yes" : "no") << " | " << fmt(v.obj.raw) << " | " << reasons << " |\n";
  }
  md << "\n## Drift\n\nSpearman rho vs run order: residuals " << fmt(rho_res, 3) << ", calibration kernel "
     << fmt(rho_cal, 3) << ((std::isfinite(rho_res) && std::fabs(rho_res) > 0.5) || (std::isfinite(rho_cal) && std::fabs(rho_cal) > 0.5) ? " - FLAGGED" : "")
     << "\n\n## Reproducibility\n\n- git commit: " << in.repro.git_commit << "\n- PresentMon commit: "
     << in.repro.presentmon_commit << "\n- driver: " << in.repro.driver << "\n- OS build: " << in.repro.os_build
     << "\n- environment hash: " << get_str(*rep.json.find("reproducibility"), "environment_hash") << "\n- seed: " << in.repro.seed
     << "\n- capture / telemetry overheads: unmeasured until the campaign\n";
  rep.markdown = md.str();
  return rep;
}

std::expected<void, std::string> write_report(IFileSystem& fs, const std::filesystem::path& dir, const Report& r) {
  if (auto d = fs.create_directories(dir); !d) return std::unexpected(d.error());
  if (auto w = fs.write_atomic(dir / "report.json", dump_canonical(r.json)); !w) return std::unexpected(w.error());
  if (auto w = fs.write_atomic(dir / "report.md", r.markdown); !w) return std::unexpected(w.error());
  if (auto w = fs.write_atomic(dir / "results.csv", r.results_csv); !w) return std::unexpected(w.error());
  return {};
}

}  // namespace vi::tune
