// vi_tune plan / run / sweep / report (see cli.h).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <sstream>

#include "commands.h"
#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/win.h"
#include "vi/procctl/shaper.h"
#include "vi/tune/sweep.h"

namespace vi::tune::cli {

using json::Value;

namespace {

constexpr std::string_view kSweepMetaFile = "vi_tune_sweep.json";

// Smoothness sweeps over frame-generation or frame-latency knobs carry the DisplayLatency p99 constraint (design (h)).
// "frame_gen" is the stand-in's contract (vi::tune::frame_generation_requested); latency knobs are matched by name
// (refrender: max_frame_latency, xell).
bool latency_relevant(std::string_view knob) {
  return knob == "frame_gen" || knob.find("latency") != std::string_view::npos || knob.find("xell") != std::string_view::npos;
}

// Default DisplayLatency p99 limit (the design gives none: docs/PHASE1_DESIGN.md "Wave-2 integration notes"): four
// refresh periods of the primary display, 66.7 ms on this machine's 60 Hz panel (config/hardware_profile.json). A game
// locked to 30 fps on that panel (Decision E) shows a frame every two vblanks and, with one frame queued, reaches the
// screen roughly two more vblanks later, so four vblanks approximate its latency (an estimate, not a measurement). The
// limit lets frame generation smooth the display cadence but never accepts it when it makes the game respond worse
// than the 30 fps lock it would replace. --latency-limit-ms overrides it; report.json records the value and its source.
constexpr double kLatencyLimitVblanks = 4;
constexpr uint32_t kAssumedRefreshHz = 60;  // primary panel mode, config/hardware_profile.json (never DWM timing)

// Planning estimate per run (only the budget check uses it): fixed-work runs at the panel's 60 fps (faster runs finish
// sooner), 20 s for launch + teardown (an estimate), plus the full cooldown cap. --minutes-per-run overrides it.
double estimate_minutes_per_run(const GameManifest& m, const RunSpec& b) {
  const bool frames = m.benchmark.kind == BenchmarkKind::Cli && m.benchmark.measure_unit == "frames";
  const double run_s = frames ? static_cast<double>(b.warmup + b.measure) / kAssumedRefreshHz : static_cast<double>(b.warmup + b.measure);
  return (run_s + 20.0 + static_cast<double>(b.cooldown_max_s)) / 60.0;
}

// Whether the run's capture measures DisplayLatency: in-process capture records app cadence and GPU metrics only
// (design (g)), and "auto" takes the first available of the manifest's preferred and fallback modes (preflight's order).
bool measures_display_latency(Env& e, const GameManifest& m, const std::string& capture) {
  if (capture != "auto") return capture != "inproc";
  for (const CaptureMode c : {m.capture.preferred, m.capture.fallback})
    if (c != CaptureMode::None && e.s.capture->availability(c).available) return c == CaptureMode::Etw;
  return true;  // nothing available: preflight refuses the run (exit 5)
}

std::filesystem::path default_out_dir(Env& e, const std::string& game, std::string_view suffix) {
  const auto t = std::chrono::sys_time<std::chrono::seconds>(std::chrono::seconds(e.s.clock->unix_ms() / 1000));
  return vi::fs::data_dir() / "tune" / "runs" / std::format("{}-{:%Y%m%d-%H%M%S}{}", game, t, suffix);
}

std::filesystem::path path_arg(const std::string& s) { return std::filesystem::path(vi::to_wide(s)); }

// Manifest for a command that launches: the launch mode is checked BEFORE knobs_from would run the title's executable,
// so an elevated token is refused (exit 7) without anything being started; a manual launch while elevated gets no
// knobs_from either (load_game).
std::expected<GameManifest, TuneError> load_for_launch(Env& e, const std::string& id, const std::string& launch_mode,
                                                       std::vector<std::string>& notes) {
  auto m = load_manifest(*e.s.fs, e.ctx.games_dir, id);
  if (!m) return m;
  if (auto l = select_launch_mode(*m, launch_mode, is_elevated(e.s)); !l) return std::unexpected(l.error());
  return load_game(e, id, notes);
}

// ---- sweep requests -----------------------------------------------------------------------------------------------
const std::vector<std::string_view> kSweepValues = {"plan", "reps", "seed", "budget-min", "minutes-per-run", "grid-cap",
                                                    "objective", "latency-limit-ms"};

struct SweepRequest {
  PlanRequest req;
  SweepPlan plan;
  bool reps_explicit = false;
  Power power;
  Objective objective = Objective::Smoothness;
  std::optional<double> latency_limit_ms;
  std::string latency_limit_source;  // "" when no limit applies
  std::vector<std::string> warnings;
  std::optional<EnvironmentInfo> env;  // queried once when needed (it includes a 2 s Defender window)
};

std::expected<std::vector<KnobAxis>, TuneError> parse_axes(const GameManifest& m, const Args& a) {
  std::vector<KnobAxis> axes;
  for (const std::string& kv : a.all("knob")) {
    const size_t eq = kv.find('=');
    if (eq == std::string::npos || eq == 0 || eq + 1 == kv.size())
      return std::unexpected(make_error(ExitCode::usage, "--knob expects knob=v1,v2,..."));
    KnobAxis axis;
    axis.knob = kv.substr(0, eq);
    const Knob* k = is_proc_knob(axis.knob) ? nullptr : m.find_knob(axis.knob);
    if (!is_proc_knob(axis.knob) && !k)
      return std::unexpected(make_error(ExitCode::usage, "unknown knob '" + axis.knob + "' (vi_tune games show " + m.id + ")"));
    std::string_view rest = std::string_view(kv).substr(eq + 1);
    while (true) {
      const size_t comma = rest.find(',');
      const std::string_view text = rest.substr(0, comma);
      if (k) {
        auto v = parse_knob_value(*k, text);
        if (!v) return std::unexpected(make_error(ExitCode::usage, "knob '" + axis.knob + "': " + v.error()));
        axis.values.push_back(std::move(*v));
      } else if (axis.knob == "proc.memory_priority") {
        auto u = parse_uint("knob proc.memory_priority", text, 0, 5);
        if (!u) return std::unexpected(u.error());
        axis.values.emplace_back(*u);
      } else {
        axis.values.emplace_back(std::string(text));
      }
      if (comma == std::string_view::npos) break;
      rest = rest.substr(comma + 1);
    }
    axes.push_back(std::move(axis));
  }
  return axes;
}

// The baseline value of every axis: the current settings, else the knob's default (the same rule as SweepRunner, so
// the plan printed here is the plan the sweep runs); process knobs take the base run spec's value.
std::expected<SettingsDelta, TuneError> baseline_of(GameAdapter& ad, const std::vector<KnobAxis>& axes, const RunSpec& base) {
  const GameManifest& m = ad.manifest();
  const auto readings = ad.read_settings();
  const Value proc = base.proc_knobs.to_json();
  SettingsDelta b;
  for (const KnobAxis& axis : axes) {
    if (is_proc_knob(axis.knob)) {
      const Value* v = proc.find(axis.knob.substr(kProcKnobPrefix.size()));
      if (!v)
        return std::unexpected(make_error(ExitCode::usage, "no baseline for process knob '" + axis.knob +
                                                               "': set it with --proc " + axis.knob.substr(kProcKnobPrefix.size()) + "=..."));
      b.emplace_back(axis.knob, v->clone());
      continue;
    }
    const auto it = std::find_if(readings.begin(), readings.end(), [&](const KnobReading& r) { return r.knob == axis.knob; });
    if (it != readings.end() && !it->value.is_null()) b.emplace_back(axis.knob, it->value.clone());
    else if (const Knob* k = m.find_knob(axis.knob); k && !k->default_value.is_null()) b.emplace_back(axis.knob, k->default_value.clone());
    else return std::unexpected(make_error(ExitCode::usage, "no current or default value for knob '" + axis.knob + "'"));
  }
  return b;
}

std::expected<SweepRequest, TuneError> sweep_request(Env& e, GameAdapter& ad, const RunSpec& base, const Args& a,
                                                     bool require_axes) {
  const GameManifest& m = ad.manifest();
  SweepRequest sr;
  PlanRequest& r = sr.req;
  if (const std::string* k = a.value("plan")) {
    const auto kind = plan_kind_from_string(*k);
    if (!kind) return std::unexpected(make_error(ExitCode::usage, "--plan must be ofat, grid or halving"));
    r.kind = *kind;
  }
  auto axes = parse_axes(m, a);
  if (!axes) return std::unexpected(axes.error());
  if (require_axes && axes->empty()) return std::unexpected(make_error(ExitCode::usage, "a sweep needs at least one --knob"));
  r.axes = std::move(*axes);
  auto seed = uint_option(a, "seed", e.s.clock->unix_ms(), 0, UINT64_MAX);
  if (!seed) return std::unexpected(seed.error());
  r.seed = *seed;
  if (const std::string* b = a.value("budget-min")) {
    auto v = parse_number("budget-min", *b, 1, 7 * 24 * 60);
    if (!v) return std::unexpected(v.error());
    r.budget_min = *v;
  }
  r.minutes_per_run = estimate_minutes_per_run(m, base);
  if (const std::string* mpr = a.value("minutes-per-run")) {
    auto v = parse_number("minutes-per-run", *mpr, 0.01, 24 * 60);
    if (!v) return std::unexpected(v.error());
    r.minutes_per_run = *v;
  }
  auto cap = uint_option(a, "grid-cap", r.grid_cap, 1, 4096);
  if (!cap) return std::unexpected(cap.error());
  r.grid_cap = static_cast<uint32_t>(*cap);
  r.null_run = !m.benchmark.null_workload.is_null();  // SweepRunner sets it the same way
  if (const std::string* o = a.value("objective")) {
    const auto obj = objective_from_string(*o);
    if (!obj) return std::unexpected(make_error(ExitCode::usage, "--objective must be smoothness, latency, efficiency or cadence_lock"));
    sr.objective = *obj;
  }
  if (r.axes.empty()) return sr;

  auto baseline = baseline_of(ad, r.axes, base);
  if (!baseline) return std::unexpected(baseline.error());
  r.baseline = std::move(*baseline);

  // Blocks: the plan's candidate count decides how many paired blocks Holm needs to be able to reach alpha. It comes
  // from a trial plan without a budget, so a budget that fits only fewer blocks never hides the candidates.
  PlanRequest trial_req = r;
  trial_req.reps = kMinBlocks;
  trial_req.budget_min = std::numeric_limits<double>::infinity();
  auto trial = make_plan(trial_req);
  if (!trial) return std::unexpected(trial.error());
  const uint32_t candidates = paired_candidates(*trial);
  const uint32_t required = required_blocks(candidates);
  if (const std::string* reps = a.value("reps")) {
    auto n = parse_uint("reps", *reps, 1, kMaxReps);  // the exact sign-flip test enumerates 2^n signs (planner.h)
    if (!n) return std::unexpected(n.error());
    r.reps = static_cast<uint32_t>(*n);
    sr.reps_explicit = true;
  } else {
    r.reps = std::min(required, kMaxReps);
  }
  sr.power = power_of(r.reps, candidates);
  if (sr.power.status() == "insufficient power")
    sr.warnings.push_back("INSUFFICIENT POWER: " + std::to_string(r.reps) + " paired block(s) for " + std::to_string(candidates) +
                          " candidate(s) can never reach Holm-adjusted alpha " + json::format_double_round_trip(kAlpha) +
                          " (needs " + std::to_string(required) + "); the report will be marked \"insufficient power\"");
  auto plan = make_plan(r);
  if (!plan) {
    TuneError err = plan.error();
    if (!sr.reps_explicit && r.reps > kMinBlocks)
      err.message += " (the default of " + std::to_string(r.reps) + " blocks is what " + std::to_string(candidates) +
                     " candidate(s) need: raise --budget-min, or pass --reps and accept insufficient power)";
    return std::unexpected(err);
  }
  sr.plan = std::move(*plan);

  const bool latency_axis = std::any_of(r.axes.begin(), r.axes.end(), [](const KnobAxis& x) { return latency_relevant(x.knob); });
  if (const std::string* l = a.value("latency-limit-ms")) {
    auto v = parse_number("latency-limit-ms", *l, 1, 10'000);
    if (!v) return std::unexpected(v.error());
    sr.latency_limit_ms = *v;
    sr.latency_limit_source = "--latency-limit-ms";
  } else if (latency_axis && sr.objective == Objective::Smoothness) {
    sr.env = e.s.telemetry->environment();
    uint32_t hz = sr.env->refresh_hz;
    std::string src = std::format("default: {} refresh periods of the primary display", kLatencyLimitVblanks);
    if (hz == 0) {
      hz = kAssumedRefreshHz;
      src += " (refresh unknown: 60 Hz assumed)";
    }
    sr.latency_limit_ms = kLatencyLimitVblanks * 1000.0 / hz;
    sr.latency_limit_source = src + std::format(" at {} Hz", hz);
  }
  if (sr.latency_limit_ms && !measures_display_latency(e, m, base.capture))
    sr.warnings.push_back("in-process capture measures no DisplayLatency, so no configuration can be shown to meet the "
                          "latency limit and the baseline stays the answer: capture with ETW (OA-4) to rank these knobs");
  return sr;
}

Value plan_summary(const SweepRequest& sr) {
  Value o = Value::object();
  o["plan"] = sr.plan.to_json();
  o["estimated_minutes"] = sr.plan.estimated_minutes();
  o["budget_min"] = sr.plan.budget_min;
  o["objective"] = to_string(sr.objective);
  o["latency_limit_ms"] = sr.latency_limit_ms ? Value(*sr.latency_limit_ms) : Value();
  o["latency_limit_source"] = sr.latency_limit_source;
  Value pw = sr.power.to_json();
  pw["reps_explicit"] = sr.reps_explicit;
  o["power"] = std::move(pw);
  return o;
}

// ---- sweep metadata: everything `report` and `--resume` need beyond the sweep journal --------------------------
struct SweepMeta {
  std::string game;
  Objective objective = Objective::Smoothness;
  std::optional<double> latency_limit_ms;
  std::string latency_limit_source;
  RunSpec base;
  ReproInfo repro;
  bool reps_explicit = false;
  // The environment when the sweep started (written as environment_at_start): only the fields the environment gate
  // compares (environment_changes). A file from an older vi_tune has none, and --resume then cannot check for a change.
  std::optional<EnvironmentInfo> env_at_start;

  Value to_json() const {
    Value o = Value::object();
    o["schema"] = 1;
    o["game"] = game;
    o["objective"] = to_string(objective);
    o["latency_limit_ms"] = latency_limit_ms ? Value(*latency_limit_ms) : Value();
    o["latency_limit_source"] = latency_limit_source;
    Value b = Value::object();
    b["launch_mode"] = base.launch_mode;
    b["warmup"] = base.warmup;
    b["measure"] = base.measure;
    b["capture"] = base.capture;
    b["proc_knobs"] = base.proc_knobs.to_json();
    b["shape_background"] = base.shape_background;
    b["power_mode"] = base.power_mode ? Value(procctl::to_string(*base.power_mode)) : Value();
    b["cooldown_max_s"] = base.cooldown_max_s;
    o["base"] = std::move(b);
    Value r = Value::object();
    r["git_commit"] = repro.git_commit;
    r["presentmon_commit"] = repro.presentmon_commit;
    r["driver"] = repro.driver;
    r["os_build"] = repro.os_build;
    o["repro"] = std::move(r);
    o["reps_explicit"] = reps_explicit;
    if (env_at_start) {
      Value env = Value::object();
      env["hags_enabled"] = env_at_start->hags_enabled ? Value(*env_at_start->hags_enabled) : Value();
      env["umd_version"] = env_at_start->umd_version;
      env["refresh_hz"] = env_at_start->refresh_hz;
      o["environment_at_start"] = std::move(env);
    }
    return o;
  }

  static std::expected<SweepMeta, std::string> from_json(const Value& v) {
    auto str = [](const Value* p) { return p && p->as_string() ? *p->as_string() : std::string(); };
    auto u32 = [](const Value* p) -> std::optional<uint32_t> {
      const auto u = p ? p->as_uint64() : std::nullopt;
      if (!u || *u > UINT32_MAX) return std::nullopt;
      return static_cast<uint32_t>(*u);
    };
    SweepMeta m;
    if (!v.find("schema") || v.find("schema")->as_int64() != std::optional<int64_t>(1)) return std::unexpected("schema must be 1");
    m.game = str(v.find("game"));
    const auto obj = objective_from_string(str(v.find("objective")));
    if (m.game.empty() || !obj) return std::unexpected("game / objective missing");
    m.objective = *obj;
    if (const Value* l = v.find("latency_limit_ms"); l && l->is_number()) m.latency_limit_ms = l->as_double();
    m.latency_limit_source = str(v.find("latency_limit_source"));
    const Value* b = v.find("base");
    if (!b || !b->is_object()) return std::unexpected("base run spec missing");
    m.base.game = m.game;
    m.base.launch_mode = str(b->find("launch_mode"));
    const auto warm = u32(b->find("warmup")), meas = u32(b->find("measure")), cool = u32(b->find("cooldown_max_s"));
    if (!warm || !meas || !cool) return std::unexpected("base warmup / measure / cooldown missing");
    m.base.warmup = *warm;
    m.base.measure = *meas;
    m.base.cooldown_max_s = *cool;
    m.base.capture = str(b->find("capture"));
    const Value* pk = b->find("proc_knobs");
    if (!pk) return std::unexpected("proc_knobs missing");
    auto proc = ProcKnobs::from_json(*pk);
    if (!proc) return std::unexpected(proc.error());
    m.base.proc_knobs = std::move(*proc);
    m.base.shape_background = b->find("shape_background") && b->find("shape_background")->as_bool() == std::optional<bool>(true);
    if (const std::string pm = str(b->find("power_mode")); !pm.empty()) {
      m.base.power_mode = parse_power_mode(pm);
      if (!m.base.power_mode) return std::unexpected("unknown power_mode '" + pm + "'");
    }
    if (const Value* r = v.find("repro")) {
      m.repro.git_commit = str(r->find("git_commit"));
      m.repro.presentmon_commit = str(r->find("presentmon_commit"));
      m.repro.driver = str(r->find("driver"));
      m.repro.os_build = str(r->find("os_build"));
    }
    m.reps_explicit = v.find("reps_explicit") && v.find("reps_explicit")->as_bool() == std::optional<bool>(true);
    if (const Value* env = v.find("environment_at_start")) {
      const Value* hags = env->find("hags_enabled");
      const Value* umd = env->find("umd_version");
      const auto hz = u32(env->find("refresh_hz"));
      if (!hags || (!hags->is_null() && !hags->as_bool()) || !umd || !umd->as_string() || !hz)
        return std::unexpected("environment_at_start must hold hags_enabled, umd_version and refresh_hz");
      EnvironmentInfo e;
      if (!hags->is_null()) e.hags_enabled = hags->as_bool();
      e.umd_version = *umd->as_string();
      e.refresh_hz = *hz;
      m.env_at_start = std::move(e);
    }
    return m;
  }
};

std::expected<SweepMeta, TuneError> read_meta(IFileSystem& fs, const std::filesystem::path& dir) {
  auto text = fs.read(dir / std::string(kSweepMetaFile));
  if (!text) return std::unexpected(make_error(ExitCode::usage, "not a vi_tune sweep directory (no vi_tune_sweep.json)"));
  json::ParseOptions po;
  auto v = json::parse(*text, po);
  if (!v) return std::unexpected(make_error(ExitCode::failure, "vi_tune_sweep.json: " + json::to_string(v.error())));
  auto m = SweepMeta::from_json(*v);
  if (!m) return std::unexpected(make_error(ExitCode::failure, "vi_tune_sweep.json: " + m.error()));
  return std::move(*m);
}

// Marks a report whose comparisons can never reach alpha ("insufficient power") in report.json and report.md, and
// records where the latency limit came from. Applied identically after a sweep and by `report`, so a regenerated
// report stays byte-identical.
void annotate(Report& r, const SweepMeta& meta) {
  Value& pw = r.json["power"];
  auto u32 = [&](const char* k) {
    const Value* x = pw.find(k);
    return x && x->as_uint64() ? static_cast<uint32_t>(*x->as_uint64()) : 0u;
  };
  const Power p = power_of(u32("blocks"), u32("candidates"));
  pw["status"] = p.status();
  pw["required_blocks"] = p.required_blocks;
  pw["reps_explicit"] = meta.reps_explicit;
  r.json["latency_limit_source"] = meta.latency_limit_source;
  if (p.status() != "insufficient power") return;
  const std::string banner = "> **INSUFFICIENT POWER**: " + std::to_string(p.blocks) + " paired block(s) for " +
                             std::to_string(p.candidates) + " candidate(s) cannot reach Holm-adjusted alpha " +
                             json::format_double_round_trip(kAlpha) + " (" + std::to_string(p.required_blocks) +
                             " blocks needed): treat every verdict as indicative only.\n\n";
  const size_t title_end = r.markdown.find("\n\n");
  r.markdown.insert(title_end == std::string::npos ? 0 : title_end + 2, banner);
}

void print_outcome(Env& e, const std::filesystem::path& dir, const Report& r, bool json_out, const Value& extra) {
  const Value* s = r.json.find("summary");
  const Value* pw = r.json.find("power");
  if (json_out) {
    Value o = extra.clone();
    o["sweep_dir"] = vi::to_utf8(dir.generic_wstring());
    o["summary"] = s ? s->clone() : Value();
    o["power"] = pw ? pw->clone() : Value();
    o["best"] = r.json.find("best") ? r.json.find("best")->clone() : Value();
    print_json(e.out(), o);
    return;
  }
  e.out() << "runs: " << (s ? s->find("runs")->dump(0) : "0") << " measured, " << (s ? s->find("valid_runs")->dump(0) : "0")
          << " valid\n";
  e.out() << "best: " << (r.best_config.empty() ? std::string("none (every run is invalid)") : r.best_config) << "\n";
  if (pw) e.out() << "statistical power: " << *pw->find("status")->as_string() << "\n";
  e.out() << "report: " << vi::to_utf8((dir / "report.md").generic_wstring()) << "\n";
}

}  // namespace

// ---- plan ---------------------------------------------------------------------------------------------------------
int cmd_plan(Context& ctx, std::span<const std::string> args) {
  // plan never applies anything. --dry-run is accepted because the design's command form (docs/PHASE1_DESIGN.md
  // "tune_cli") and the docs write it; it changes nothing.
  ArgSpec spec{{"dry-run", "json"}, kSweepValues, {"set", "knob"}, 1, 1};
  spec.values.insert(spec.values.end(), kRunSpecValues.begin(), kRunSpecValues.end());
  spec.repeated.insert(spec.repeated.end(), kRunSpecRepeated.begin(), kRunSpecRepeated.end());
  spec.flags.insert(spec.flags.end(), kRunSpecFlags.begin(), kRunSpecFlags.end());
  auto a = parse_args(args, spec);
  if (!a) return report_error(ctx, a.error());
  const bool needs_procctl = a->has("shape") || a->given("power-mode");  // the dry runs read through IProcCtl
  auto env = open_env(ctx, needs_procctl);
  if (!env) return report_error(ctx, env.error());
  Env& e = **env;
  std::vector<std::string> notes;
  auto m = load_game(e, a->positional[0], notes);
  if (!m) return report_error(ctx, m.error());
  auto base = base_spec(*m, *a);
  if (!base) return report_error(ctx, base.error());
  auto delta = settings_from_args(*m, *a);
  if (!delta) return report_error(ctx, delta.error());
  ManifestAdapter ad(e.s, *m);

  Value doc = Value::object();
  doc["game"] = m->id;
  doc["applies_nothing"] = true;
  auto wp = ad.plan(*delta);
  if (!wp) return report_error(ctx, wp.error());
  Value settings = wp->to_json();
  settings["diff"] = wp->describe();
  doc["settings"] = std::move(settings);

  const bool elevated = is_elevated(e.s);
  Value launch = Value::object();
  launch["elevated"] = elevated;
  if (auto l = select_launch_mode(*m, base->launch_mode, elevated)) {
    launch["mode"] = (*l)->name;
    launch["kind"] = to_string((*l)->kind);
  } else {
    launch["refused"] = to_string(l.error());
  }
  doc["launch"] = std::move(launch);

  Value cap = Value::object();
  std::vector<CaptureMode> order;
  if (base->capture == "auto") {
    order.push_back(m->capture.preferred);
    if (m->capture.fallback != CaptureMode::None) order.push_back(m->capture.fallback);
  } else {
    order.push_back(*capture_mode_from_string(base->capture));
  }
  cap["requested"] = base->capture;
  Value modes = Value::array();
  for (CaptureMode c : order) {
    const CaptureAvailability av = e.s.capture->availability(c);
    Value x = Value::object();
    x["mode"] = to_string(c);
    x["available"] = av.available;
    if (!av.available) {
      x["reason"] = av.reason;
      x["owner_action"] = av.owner_action;
    }
    modes.push(std::move(x));
  }
  cap["modes"] = std::move(modes);
  doc["capture"] = std::move(cap);
  doc["proc_knobs"] = base->proc_knobs.to_json();

  doc["power_mode"] = Value();
  if (base->power_mode) {
    procctl::PowerModeRequest pr;
    pr.ac = pr.dc = *base->power_mode;
    doc["power_mode"] = e.s.procctl->power_describe(pr);
  }
  doc["shaping"] = Value();
  if (base->shape_background) {
    // Preview with this process as the target: the plan made at launch also excludes the game's tree and launchers.
    auto self = procctl::identify(GetCurrentProcessId());
    procctl::ShaperConfig sc;
    for (const std::string& l : m->launcher_images) sc.launcher_images.push_back(vi::to_wide(l));
    if (self) doc["shaping"] = procctl::describe(e.s.procctl->shape_plan(*self, sc));
  }

  doc["sweep"] = Value();
  std::vector<std::string> warnings;
  if (a->given("knob")) {
    auto sr = sweep_request(e, ad, *base, *a, true);
    if (!sr) return report_error(ctx, sr.error());
    doc["sweep"] = plan_summary(*sr);
    warnings = sr->warnings;
    doc["sweep"]["describe"] = sr->power.describe();
  }
  Value n = Value::array();
  for (const std::string& s : notes) n.push(s);
  doc["notes"] = std::move(n);

  if (a->has("json")) {
    print_json(e.out(), doc);
    for (const std::string& w : warnings) e.err() << "warning: " << w << "\n";
    return 0;
  }
  std::ostream& o = e.out();
  o << "DRY RUN - nothing is applied\n\n" << wp->describe();
  o << "launch: ";
  if (const Value* r = doc["launch"].find("refused")) o << "REFUSED (" << *r->as_string() << ")\n";
  else o << *doc["launch"].find("mode")->as_string() << " (" << *doc["launch"].find("kind")->as_string() << ")\n";
  o << "capture " << base->capture << ":";
  for (const Value& x : *doc["capture"].find("modes")->as_array())
    o << " " << *x.find("mode")->as_string() << (x.find("available")->as_bool() == std::optional<bool>(true) ? " available" : " UNAVAILABLE");
  o << "\nprocess knobs: " << base->proc_knobs.to_json().dump(0) << "\n";
  o << "power mode: " << (base->power_mode ? *doc["power_mode"].as_string() : std::string("unchanged (opt-in: --power-mode)")) << "\n";
  o << "background shaping: " << (base->shape_background ? "preview\n" + (doc["shaping"].as_string() ? *doc["shaping"].as_string() : std::string())
                                                         : std::string("off (opt-in: --shape)\n"));
  if (const Value* sw = doc.find("sweep"); sw && !sw->is_null()) {
    o << "sweep: " << *sw->find("plan")->find("kind")->as_string() << ", " << sw->find("plan")->find("configs")->as_array()->size()
      << " configuration(s), " << sw->find("plan")->find("runs")->as_array()->size() << " planned run(s), ~"
      << std::lround(*sw->find("estimated_minutes")->as_double()) << " of " << sw->find("budget_min")->dump(0) << " min\n";
    if (const Value* l = sw->find("latency_limit_ms"); l && !l->is_null())
      o << "latency limit: DisplayLatency p99 <= " << l->dump(0) << " ms (" << *sw->find("latency_limit_source")->as_string() << ")\n";
    o << *sw->find("describe")->as_string() << "\n";
  }
  for (const std::string& s : notes) o << "note: " << s << "\n";
  for (const std::string& w : warnings) e.err() << "warning: " << w << "\n";
  return 0;
}

// ---- run ----------------------------------------------------------------------------------------------------------
int cmd_run(Context& ctx, std::span<const std::string> args) {
  ArgSpec spec{{"json"}, {"out"}, {"set"}, 1, 1};
  spec.values.insert(spec.values.end(), kRunSpecValues.begin(), kRunSpecValues.end());
  spec.repeated.insert(spec.repeated.end(), kRunSpecRepeated.begin(), kRunSpecRepeated.end());
  spec.flags.insert(spec.flags.end(), kRunSpecFlags.begin(), kRunSpecFlags.end());
  auto a = parse_args(args, spec);
  if (!a) return report_error(ctx, a.error());
  auto env = open_env(ctx, true);
  if (!env) return report_error(ctx, env.error());
  Env& e = **env;
  std::vector<std::string> notes;
  auto m = load_for_launch(e, a->positional[0], a->value("launch-mode") ? *a->value("launch-mode") : std::string(), notes);
  if (!m) return report_error(ctx, m.error());
  auto spec_r = base_spec(*m, *a);
  if (!spec_r) return report_error(ctx, spec_r.error());
  RunSpec rs = std::move(*spec_r);
  auto delta = settings_from_args(*m, *a);
  if (!delta) return report_error(ctx, delta.error());
  rs.settings_delta = std::move(*delta);
  rs.reps = 1;
  rs.fg_requested = frame_generation_requested(rs.settings_delta);
  for (const std::string& n : notes) e.err() << "note: " << n << "\n";

  ManifestAdapter ad(e.s, *m);
  Orchestrator orch(e.s, ad);
  auto pre = orch.preflight(rs);
  if (!pre) return report_error(ctx, pre.error());
  for (const std::string& w : pre->warnings) e.err() << "warning: " << w << "\n";
  const std::filesystem::path out = a->value("out") ? path_arg(*a->value("out")) : default_out_dir(e, m->id, "-run");
  RunContext rc;
  rc.run_dir = out / run_dir_name(0);
  rc.capture_mode = pre->capture_mode;
  rc.env_at_sweep_start = pre->env;
  e.err() << "run: " << m->id << " (capture " << to_string(pre->capture_mode) << ")\n";
  auto summary = orch.run_once(rs, rc);
  if (!summary) return report_error(ctx, summary.error());
  const bool valid = summary->find("valid")->as_bool() == std::optional<bool>(true);
  if (a->has("json")) {
    print_json(e.out(), *summary);
  } else {
    e.out() << "run " << (valid ? "VALID" : "INVALID");
    if (const Value* f = summary->find("gates")->find("failures"); f && f->as_array())
      for (const Value& x : *f->as_array())
        e.out() << "\n  " << *x.find("gate")->as_string() << ": " << *x.find("reason")->as_string();
    if (const Value* bw = summary->find("benchmark_window"); bw && bw->as_string()) {
      const std::string& rule = *bw->as_string();
      e.out() << "\nframe window: "
              << (pre->capture_mode == CaptureMode::Inproc
                      ? "the title's in-process measured frames (benchmark.window " + rule + " applies to ETW capture)"
                      : rule + " (benchmark.window)")
              << ", " << summary->find("frames_measured")->dump(0) << " frame(s) measured";
    }
    e.out() << "\nsummary: " << vi::to_utf8((rc.run_dir / "summary.json").generic_wstring()) << "\n";
  }
  return valid ? 0 : static_cast<int>(ExitCode::all_runs_invalid);
}

// ---- sweep --------------------------------------------------------------------------------------------------------
int cmd_sweep(Context& ctx, std::span<const std::string> args) {
  ArgSpec spec{{"json"}, kSweepValues, {"knob"}, 1, 1};
  spec.values.insert(spec.values.end(), {"out", "resume"});
  spec.values.insert(spec.values.end(), kRunSpecValues.begin(), kRunSpecValues.end());
  spec.repeated.insert(spec.repeated.end(), kRunSpecRepeated.begin(), kRunSpecRepeated.end());
  spec.flags.insert(spec.flags.end(), kRunSpecFlags.begin(), kRunSpecFlags.end());
  auto a = parse_args(args, spec);
  if (!a) return report_error(ctx, a.error());
  const bool resume = a->given("resume");
  const bool only_json_flag = a->flags.empty() || (a->flags.size() == 1 && a->has("json"));
  if (resume && (a->values.size() > 1 || !only_json_flag))
    return report_error(ctx, make_error(ExitCode::usage, "--resume takes no other option: the sweep directory holds its spec"));
  auto env = open_env(ctx, true);
  if (!env) return report_error(ctx, env.error());
  Env& e = **env;
  const std::string& game = a->positional[0];

  SweepSpec ss;
  SweepMeta meta;
  std::vector<std::string> notes, warnings;
  if (resume) {
    ss.sweep_dir = path_arg(*a->value("resume"));
    auto rm = read_meta(*e.s.fs, ss.sweep_dir);
    if (!rm) return report_error(ctx, rm.error());
    meta = std::move(*rm);
    if (meta.game != game) return report_error(ctx, make_error(ExitCode::usage, "the sweep directory belongs to '" + meta.game + "'"));
    // A change while the sweep was stopped would make the remaining runs incomparable with the journaled ones, and the
    // environment gate of a resumed run compares only with the moment it resumed: check against the sweep's start.
    if (meta.env_at_start) {
      std::string changed;
      for (const std::string& c : environment_changes(*meta.env_at_start, e.s.telemetry->environment()))
        changed += (changed.empty() ? "" : "; ") + c;
      if (!changed.empty())
        return report_error(ctx, make_error(ExitCode::usage, "cannot resume: " + changed +
                                                                 ". Runs measured before and after the change are not "
                                                                 "comparable: start a new sweep with a new --out"));
    } else {
      warnings.push_back("vi_tune_sweep.json records no sweep-start environment (written by an older vi_tune): a "
                         "driver, HAGS or refresh-rate change made while the sweep was stopped cannot be detected");
    }
  } else {
    meta.game = game;
    if (const std::string* l = a->value("launch-mode")) meta.base.launch_mode = *l;
  }
  auto m = load_for_launch(e, game, meta.base.launch_mode, notes);
  if (!m) return report_error(ctx, m.error());
  ManifestAdapter ad(e.s, *m);
  if (!resume) {
    auto base = base_spec(*m, *a);
    if (!base) return report_error(ctx, base.error());
    auto sr = sweep_request(e, ad, *base, *a, true);
    if (!sr) return report_error(ctx, sr.error());
    warnings = sr->warnings;
    meta.base = std::move(*base);
    meta.base.reps = sr->req.reps;
    meta.objective = sr->objective;
    meta.latency_limit_ms = sr->latency_limit_ms;
    meta.latency_limit_source = sr->latency_limit_source;
    meta.reps_explicit = sr->reps_explicit;
    meta.repro.git_commit = ctx.git_commit;
    meta.repro.presentmon_commit = e.s.capture->presentmon_commit();
    const EnvironmentInfo env_info = sr->env ? *sr->env : e.s.telemetry->environment();
    meta.repro.driver = env_info.umd_version;
    meta.repro.os_build = env_info.os_build;
    meta.env_at_start = env_info;
    ss.plan = std::move(sr->req);
    ss.sweep_dir = a->value("out") ? path_arg(*a->value("out")) : default_out_dir(e, m->id, "");
    // The sweep journal marks a started sweep. A directory holding only vi_tune_sweep.json comes from a sweep refused
    // before its plan was journaled (e.g. exit 6): it has nothing to resume, so it is reused.
    if (e.s.fs->exists(ss.sweep_dir / std::string(kSweepJournalName)))
      return report_error(ctx, make_error(ExitCode::usage, "the directory already holds a sweep: resume it with --resume, or use a new --out"));
    if (auto d = e.s.fs->create_directories(ss.sweep_dir); !d)
      return report_error(ctx, make_error(ExitCode::failure, "cannot create the sweep directory: " + d.error()));
    if (auto w = e.s.fs->write_atomic(ss.sweep_dir / std::string(kSweepMetaFile), dump_canonical(meta.to_json())); !w)
      return report_error(ctx, make_error(ExitCode::failure, "cannot write vi_tune_sweep.json: " + w.error()));
    e.err() << sr->power.describe() << "\n";
  }
  ss.base = meta.base;
  ss.objective = meta.objective;
  ss.latency_limit_ms = meta.latency_limit_ms;
  ss.repro = meta.repro;
  if (ss.base.cooldown_max_s == 0) ss.idle_baseline_s = 0;  // no cooldown: no idle baseline to compare against
  for (const std::string& n : notes) e.err() << "note: " << n << "\n";
  for (const std::string& w : warnings) e.err() << "warning: " << w << "\n";
  if (ss.latency_limit_ms)
    e.err() << "latency limit: DisplayLatency p99 <= " << json::format_double_round_trip(*ss.latency_limit_ms) << " ms ("
            << meta.latency_limit_source << ")\n";
  e.err() << "sweep directory: " << vi::to_utf8(ss.sweep_dir.generic_wstring()) << "\n";

  SweepRunner runner(e.s, ad);
  runner.stop_requested = ctx.stop_requested;
  runner.progress = [&e](std::string_view msg) { e.err() << msg << "\n" << std::flush; };
  auto outcome = runner.run(ss, resume);
  if (!outcome) {
    const TuneError& err = outcome.error();
    const int code = report_error(ctx, err);
    if (e.s.fs->exists(ss.sweep_dir / std::string(kSweepJournalName)))
      e.err() << "the sweep is resumable: vi_tune sweep " << game << " --resume " << vi::to_utf8(ss.sweep_dir.generic_wstring()) << "\n";
    return code;
  }
  annotate(outcome->report, meta);
  if (auto w = write_report(*e.s.fs, ss.sweep_dir, outcome->report); !w)
    return report_error(ctx, make_error(ExitCode::failure, "cannot write the report: " + w.error()));
  Value extra = Value::object();
  extra["complete"] = outcome->complete;
  extra["stopped"] = outcome->stopped;
  extra["runs_executed"] = outcome->runs_executed;
  print_outcome(e, ss.sweep_dir, outcome->report, a->has("json"), extra);
  if (outcome->stopped) {
    e.err() << "stopped by Ctrl+C after " << outcome->runs_executed << " run(s) of this invocation; every change was "
            << "restored. Resume: vi_tune sweep " << game << " --resume " << vi::to_utf8(ss.sweep_dir.generic_wstring()) << "\n";
    return static_cast<int>(ExitCode::failure);
  }
  return outcome->report.all_invalid ? static_cast<int>(ExitCode::all_runs_invalid) : 0;
}

// ---- report -------------------------------------------------------------------------------------------------------
int cmd_report(Context& ctx, std::span<const std::string> args) {
  auto a = parse_args(args, {{"json"}, {}, {}, 1, 1});
  if (!a) return report_error(ctx, a.error());
  auto env = open_env(ctx, false);
  if (!env) return report_error(ctx, env.error());
  Env& e = **env;
  const std::filesystem::path dir = path_arg(a->positional[0]);
  auto meta = read_meta(*e.s.fs, dir);
  if (!meta) return report_error(ctx, meta.error());
  auto rep = report_from_journal(*e.s.fs, dir, meta->game, meta->objective, meta->latency_limit_ms, meta->repro);
  if (!rep) return report_error(ctx, rep.error());
  annotate(*rep, *meta);
  if (auto w = write_report(*e.s.fs, dir, *rep); !w)
    return report_error(ctx, make_error(ExitCode::failure, "cannot write the report: " + w.error()));
  print_outcome(e, dir, *rep, a->has("json"), Value::object());
  return 0;
}

}  // namespace vi::tune::cli
