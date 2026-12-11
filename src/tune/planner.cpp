// Sweep planner + sweep journal (see vi/tune/planner.h).
#include "vi/tune/planner.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

#include "tune_util.h"
#include "vi/core/json_read.h"
#include "vi/tune/stats.h"

namespace vi::tune {

using json::Value;

const char* to_string(PlanKind k) {
  switch (k) {
    case PlanKind::Grid: return "grid";
    case PlanKind::Ofat: return "ofat";
    case PlanKind::Halving: return "halving";
  }
  return "?";
}

std::optional<PlanKind> plan_kind_from_string(std::string_view s) {
  if (s == "grid") return PlanKind::Grid;
  if (s == "ofat") return PlanKind::Ofat;
  if (s == "halving") return PlanKind::Halving;
  return std::nullopt;
}

namespace {

// Random streams of one plan seed, so the phases of a plan never share draws: the paired blocks of a grid / ofat plan,
// the screening order of a halving plan, and its paired blocks after screening (halving_final).
constexpr uint64_t kStreamBlocks = 1;
constexpr uint64_t kStreamScreening = 0x5C2EE7;
constexpr uint64_t kStreamHalvingBlocks = 2;

std::mt19937_64 plan_rng(uint64_t seed, uint64_t stream) {
  std::seed_seq seq{static_cast<uint32_t>(seed), static_cast<uint32_t>(seed >> 32), static_cast<uint32_t>(stream),
                    static_cast<uint32_t>(stream >> 32)};
  return std::mt19937_64(seq);
}

std::string config_id(size_t i) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "c%02zu", i);
  return buf;
}

const Value* baseline_value(const SettingsDelta& base, const std::string& knob) {
  for (const auto& [k, v] : base)
    if (k == knob) return &v;
  return nullptr;
}

}  // namespace

Value ConfigSpec::to_json() const {
  Value o = Value::object();
  o["id"] = id;
  o["baseline"] = baseline;
  o["delta"] = detail::delta_to_json(delta);
  return o;
}

Value PlannedRun::to_json() const {
  Value o = Value::object();
  o["index"] = index;
  o["phase"] = phase;
  o["block"] = block;
  o["config_id"] = config_id;
  return o;
}

double SweepPlan::estimated_minutes() const { return static_cast<double>(runs.size()) * minutes_per_run; }

const ConfigSpec* SweepPlan::find_config(std::string_view id) const {
  for (const ConfigSpec& c : configs)
    if (c.id == id) return &c;
  return nullptr;
}

Value SweepPlan::to_json() const {
  Value o = Value::object();
  o["kind"] = to_string(kind);
  o["seed"] = seed;
  o["reps"] = reps;
  o["budget_min"] = budget_min;
  o["minutes_per_run"] = minutes_per_run;
  o["awaiting_final"] = awaiting_final;
  Value cs = Value::array();
  for (const ConfigSpec& c : configs) cs.push(c.to_json());
  o["configs"] = std::move(cs);
  Value rs = Value::array();
  for (const PlannedRun& r : runs) rs.push(r.to_json());
  o["runs"] = std::move(rs);
  return o;
}

std::expected<SweepPlan, std::string> SweepPlan::from_json(const Value& v) {
  SweepPlan p;
  const Value* kind = v.find("kind");
  if (!kind || !kind->as_string()) return std::unexpected("plan: missing kind");
  const auto k = plan_kind_from_string(*kind->as_string());
  if (!k) return std::unexpected("plan: unknown kind");
  p.kind = *k;
  auto u64 = [&](std::string_view key) -> std::optional<uint64_t> {
    const Value* x = v.find(key);
    return x ? x->as_uint64() : std::nullopt;
  };
  auto dbl = [&](std::string_view key) -> std::optional<double> {
    const Value* x = v.find(key);
    return x ? x->as_double() : std::nullopt;
  };
  const auto seed = u64("seed");
  const auto reps = u64("reps");
  const auto budget = dbl("budget_min");
  const auto mpr = dbl("minutes_per_run");
  if (!seed || !reps || !budget || !mpr) return std::unexpected("plan: missing seed / reps / budget");
  if (*reps < 2 || *reps > kMaxReps) return std::unexpected("plan: reps out of range (2.." + std::to_string(kMaxReps) + ")");
  p.seed = *seed;
  p.reps = static_cast<uint32_t>(*reps);
  p.budget_min = *budget;
  p.minutes_per_run = *mpr;
  if (const Value* a = v.find("awaiting_final")) p.awaiting_final = a->as_bool().value_or(false);
  const Value* cs = v.find("configs");
  const Value* rs = v.find("runs");
  if (!cs || !cs->as_array() || !rs || !rs->as_array()) return std::unexpected("plan: missing configs / runs");
  for (const Value& c : *cs->as_array()) {
    ConfigSpec s;
    const Value* id = c.find("id");
    const Value* d = c.find("delta");
    if (!id || !id->as_string() || !d || !d->as_array()) return std::unexpected("plan: malformed config");
    s.id = *id->as_string();
    if (const Value* b = c.find("baseline")) s.baseline = b->as_bool().value_or(false);
    auto delta = detail::delta_from_json(*d->as_array());
    if (!delta) return std::unexpected("plan: malformed delta");
    s.delta = std::move(*delta);
    p.configs.push_back(std::move(s));
  }
  for (const Value& r : *rs->as_array()) {
    PlannedRun pr;
    const Value* idx = r.find("index");
    const Value* ph = r.find("phase");
    const Value* bl = r.find("block");
    const Value* ci = r.find("config_id");
    if (!idx || !ph || !bl || !ci || !idx->as_uint64() || !ph->as_string() || !bl->as_uint64() || !ci->as_string())
      return std::unexpected("plan: malformed run");
    pr.index = static_cast<uint32_t>(*idx->as_uint64());
    pr.phase = *ph->as_string();
    pr.block = static_cast<uint32_t>(*bl->as_uint64());
    pr.config_id = *ci->as_string();
    p.runs.push_back(std::move(pr));
  }
  return p;
}

std::vector<PlannedRun> paired_blocks(const std::vector<std::string>& config_ids, uint32_t reps, uint64_t seed,
                                      uint32_t first_index, uint64_t stream) {
  std::mt19937_64 rng = plan_rng(seed, stream);
  std::vector<PlannedRun> out;
  uint32_t idx = first_index;
  for (uint32_t b = 0; b < reps; ++b) {
    const auto perm = stats::random_permutation(rng, static_cast<uint32_t>(config_ids.size()));
    for (uint32_t i : perm) out.push_back({idx++, "paired", b, config_ids[i]});
  }
  return out;
}

std::expected<SweepPlan, TuneError> make_plan(const PlanRequest& req) {
  auto usage = [](std::string m) { return std::unexpected(make_error(ExitCode::usage, std::move(m))); };
  if (req.axes.empty()) return usage("a sweep needs at least one knob axis");
  if (req.reps < 2) return usage("reps must be >= 2 (6 recommended: 5 paired blocks can never reach p < 0.05)");
  if (req.reps > kMaxReps)
    return usage("reps must be <= " + std::to_string(kMaxReps) + " (the exact sign-flip test enumerates 2^reps signs)");
  if (!(req.minutes_per_run > 0) || !(req.budget_min > 0)) return usage("budget and minutes per run must be positive");
  for (const KnobAxis& a : req.axes) {
    if (a.values.empty()) return usage("knob axis '" + a.knob + "' has no values");
    if (!baseline_value(req.baseline, a.knob)) return usage("no baseline value for knob '" + a.knob + "'");
    for (size_t i = 0; i < a.values.size(); ++i)
      for (size_t j = i + 1; j < a.values.size(); ++j)
        if (a.values[i] == a.values[j]) return usage("knob axis '" + a.knob + "' lists a value twice");
  }
  SweepPlan p;
  p.kind = req.kind;
  p.seed = req.seed;
  p.reps = req.reps;
  p.budget_min = req.budget_min;
  p.minutes_per_run = req.minutes_per_run;

  ConfigSpec base;
  base.id = config_id(0);
  base.baseline = true;
  for (const KnobAxis& a : req.axes) base.delta.emplace_back(a.knob, baseline_value(req.baseline, a.knob)->clone());
  p.configs.push_back(base);

  auto same_as_baseline = [&](const SettingsDelta& d) {
    for (size_t i = 0; i < d.size(); ++i)
      if (!(d[i].second == base.delta[i].second)) return false;
    return true;
  };

  if (req.kind == PlanKind::Ofat) {
    for (size_t ai = 0; ai < req.axes.size(); ++ai) {
      for (const Value& v : req.axes[ai].values) {
        if (v == base.delta[ai].second) continue;
        ConfigSpec c;
        c.id = config_id(p.configs.size());
        c.delta = base.delta;
        for (auto& kv : c.delta) kv.second = kv.second.clone();
        c.delta[ai].second = v.clone();
        p.configs.push_back(std::move(c));
      }
    }
  } else {
    size_t total = 1;
    for (const KnobAxis& a : req.axes) {
      total *= a.values.size();
      if (total > req.grid_cap)
        return usage("grid has more than " + std::to_string(req.grid_cap) + " configurations: use ofat or fewer values");
    }
    std::vector<size_t> idx(req.axes.size(), 0);
    for (size_t n = 0; n < total; ++n) {
      SettingsDelta d;
      for (size_t ai = 0; ai < req.axes.size(); ++ai) d.emplace_back(req.axes[ai].knob, req.axes[ai].values[idx[ai]].clone());
      if (!same_as_baseline(d)) {
        ConfigSpec c;
        c.id = config_id(p.configs.size());
        c.delta = std::move(d);
        p.configs.push_back(std::move(c));
      }
      for (size_t ai = req.axes.size(); ai-- > 0;) {  // odometer, last axis fastest
        if (++idx[ai] < req.axes[ai].values.size()) break;
        idx[ai] = 0;
      }
    }
  }
  if (p.configs.size() < 2) return usage("every planned value equals the baseline: nothing to compare");

  std::vector<std::string> ids;
  for (const ConfigSpec& c : p.configs) ids.push_back(c.id);
  uint32_t next = 0;
  if (req.null_run) p.runs.push_back({next++, "null", 0, "null"});
  if (req.kind == PlanKind::Halving) {
    std::mt19937_64 rng = plan_rng(req.seed, kStreamScreening);
    const auto perm = stats::random_permutation(rng, static_cast<uint32_t>(ids.size()));
    for (uint32_t i : perm) p.runs.push_back({next++, "screen", 0, ids[i]});
    p.awaiting_final = true;
    // Screening plus at least the baseline and one survivor in paired blocks must fit.
    const double min_total = p.estimated_minutes() + 2.0 * req.reps * req.minutes_per_run;
    if (min_total > req.budget_min)
      return usage("halving needs at least " + std::to_string(static_cast<int>(std::ceil(min_total))) +
                   " min; the budget is " + std::to_string(static_cast<int>(req.budget_min)) + " min");
  } else {
    auto blocks = paired_blocks(ids, req.reps, req.seed, next, kStreamBlocks);
    p.runs.insert(p.runs.end(), blocks.begin(), blocks.end());
    if (p.estimated_minutes() > req.budget_min)
      return usage("the plan needs " + std::to_string(static_cast<int>(std::ceil(p.estimated_minutes()))) +
                   " min, over the " + std::to_string(static_cast<int>(req.budget_min)) +
                   " min budget: use --plan halving, fewer values or a larger budget");
  }
  return p;
}

std::expected<std::vector<PlannedRun>, TuneError> halving_final(SweepPlan& plan,
                                                                const std::vector<std::pair<std::string, double>>& screen) {
  if (plan.kind != PlanKind::Halving || !plan.awaiting_final)
    return std::unexpected(make_error(ExitCode::usage, "not a halving plan awaiting its final phase"));
  std::vector<std::pair<std::string, double>> cands;
  for (const auto& [id, v] : screen) {
    const ConfigSpec* c = plan.find_config(id);
    if (!c || c->baseline || !std::isfinite(v)) continue;
    cands.emplace_back(id, v);
  }
  if (cands.empty())
    return std::unexpected(make_error(ExitCode::all_runs_invalid, "no screening run of a candidate produced a valid objective"));
  // Higher oriented objective first; ties by config id so the result never depends on input order.
  std::sort(cands.begin(), cands.end(), [](const auto& a, const auto& b) {
    if (a.second != b.second) return a.second > b.second;
    return a.first < b.first;
  });
  const size_t candidates = static_cast<size_t>(std::count_if(plan.configs.begin(), plan.configs.end(),
                                                              [](const ConfigSpec& c) { return !c.baseline; }));
  size_t keep = std::max<size_t>(1, (candidates + 2) / 3);
  keep = std::min(keep, cands.size());
  const double remaining = plan.budget_min - plan.estimated_minutes();
  const double per_config = static_cast<double>(plan.reps) * plan.minutes_per_run;
  const size_t fit = remaining > 0 ? static_cast<size_t>(std::floor(remaining / per_config + 1e-9)) : 0;
  if (fit < 2)
    return std::unexpected(make_error(ExitCode::usage, "the remaining budget cannot fit the paired phase"));
  keep = std::min(keep, fit - 1);  // the baseline takes one slot
  std::vector<std::string> ids{plan.configs.front().id};
  for (size_t i = 0; i < keep; ++i) ids.push_back(cands[i].first);
  const uint32_t first = plan.runs.empty() ? 0 : plan.runs.back().index + 1;
  auto runs = paired_blocks(ids, plan.reps, plan.seed, first, kStreamHalvingBlocks);
  plan.runs.insert(plan.runs.end(), runs.begin(), runs.end());
  plan.awaiting_final = false;
  return runs;
}

// ---- sweep journal --------------------------------------------------------------------------------------------

std::optional<uint32_t> SweepJournalState::next_run(const SweepPlan& p) const {
  for (const PlannedRun& r : p.runs)
    if (std::find(done.begin(), done.end(), r.index) == done.end()) return r.index;
  return std::nullopt;
}

std::expected<SweepJournalState, std::string> read_sweep_journal(IFileSystem& fs, const std::filesystem::path& sweep_dir) {
  SweepJournalState st;
  const auto path = sweep_dir / std::string(kSweepJournalName);
  if (!fs.exists(path)) return st;
  auto text = fs.read(path);
  if (!text) return std::unexpected("cannot read the sweep journal: " + text.error());
  size_t pos = 0;
  size_t line_no = 0;
  while (pos < text->size()) {
    const size_t nl = text->find('\n', pos);
    ++line_no;
    if (nl == std::string::npos) {  // torn last line: the append never completed
      st.torn_tail = true;
      break;
    }
    const std::string_view line(text->data() + pos, nl - pos);
    pos = nl + 1;
    if (line.empty()) continue;
    json::ParseOptions po;
    auto v = json::parse(line, po);
    if (!v) return std::unexpected("sweep journal line " + std::to_string(line_no) + " is corrupt");
    const Value* ev = v->find("event");
    if (!ev || !ev->as_string()) return std::unexpected("sweep journal line " + std::to_string(line_no) + " has no event");
    const std::string& e = *ev->as_string();
    if (e == "plan") {
      const Value* pl = v->find("plan");
      if (!pl) return std::unexpected("sweep journal: plan event without a plan");
      auto p = SweepPlan::from_json(*pl);
      if (!p) return std::unexpected(p.error());
      st.plan = std::move(*p);
    } else if (e == "run") {
      const Value* idx = v->find("index");
      const Value* res = v->find("result");
      if (!idx || !idx->as_uint64() || !res) return std::unexpected("sweep journal: malformed run event");
      st.done.push_back(static_cast<uint32_t>(*idx->as_uint64()));
      st.results.push_back(res->clone());
    } else if (e == "final_plan") {
      if (!st.plan) return std::unexpected("sweep journal: final_plan before plan");
      const Value* runs = v->find("runs");
      if (!runs || !runs->as_array()) return std::unexpected("sweep journal: malformed final_plan");
      for (const Value& r : *runs->as_array()) {
        PlannedRun pr;
        pr.index = static_cast<uint32_t>(r.find("index") ? r.find("index")->as_uint64().value_or(0) : 0);
        pr.phase = r.find("phase") && r.find("phase")->as_string() ? *r.find("phase")->as_string() : "paired";
        pr.block = static_cast<uint32_t>(r.find("block") ? r.find("block")->as_uint64().value_or(0) : 0);
        pr.config_id = r.find("config_id") && r.find("config_id")->as_string() ? *r.find("config_id")->as_string() : "";
        st.plan->runs.push_back(std::move(pr));
      }
      st.plan->awaiting_final = false;
    } else {
      return std::unexpected("sweep journal: unknown event '" + e + "'");
    }
  }
  return st;
}

std::expected<void, std::string> append_sweep_journal(IFileSystem& fs, const std::filesystem::path& sweep_dir,
                                                      const Value& event) {
  const auto path = sweep_dir / std::string(kSweepJournalName);
  std::string text;
  if (fs.exists(path)) {
    auto t = fs.read(path);
    if (!t) return std::unexpected("cannot read the sweep journal: " + t.error());
    text = std::move(*t);
    // A torn last line (crash during an earlier append) is dropped before appending.
    if (!text.empty() && text.back() != '\n') {
      const size_t last_newline = text.rfind('\n');
      text.resize(last_newline == std::string::npos ? 0 : last_newline + 1);
    }
  }
  json::DumpOptions o;
  o.indent = 0;
  o.round_trip_doubles = true;
  text += event.dump(o);
  text += "\n";
  return fs.write_atomic(path, text);
}

}  // namespace vi::tune
