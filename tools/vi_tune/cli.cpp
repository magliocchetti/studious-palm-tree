// vi_tune dispatch and the pieces every command shares (see cli.h / commands.h).
#include <algorithm>
#include <charconv>
#include <cmath>
#include <istream>
#include <sstream>

#include "commands.h"
#include "vi/core/win.h"
#include "vi/tune/settings_txn.h"

namespace vi::tune::cli {

using json::Value;

// ---- console ------------------------------------------------------------------------------------------------------
namespace {

class StreamConsole final : public OwnerConsole {
 public:
  StreamConsole(std::istream& in, std::ostream& out) : in_(in), out_(out) {}
  bool confirm(std::string_view message) override {
    const auto a = ask(std::string(message) + " [y/N]");
    return a && (*a == "y" || *a == "Y" || *a == "yes");
  }
  void info(std::string_view message) override { out_ << message << "\n" << std::flush; }
  std::optional<std::string> ask(std::string_view question) override {
    out_ << question << " > " << std::flush;
    std::string line;
    if (!std::getline(in_, line)) return std::nullopt;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
  }

 private:
  std::istream& in_;
  std::ostream& out_;
};

}  // namespace

std::shared_ptr<OwnerConsole> stream_console(std::istream& in, std::ostream& out) {
  return std::make_shared<StreamConsole>(in, out);
}

// ---- arguments ----------------------------------------------------------------------------------------------------
const std::string* Args::value(std::string_view option) const {
  auto it = values.find(option);
  return it == values.end() || it->second.empty() ? nullptr : &it->second.back();
}

std::vector<std::string> Args::all(std::string_view option) const {
  auto it = values.find(option);
  return it == values.end() ? std::vector<std::string>{} : it->second;
}

std::expected<Args, TuneError> parse_args(std::span<const std::string> args, const ArgSpec& spec) {
  auto in = [](const std::vector<std::string_view>& v, std::string_view s) { return std::find(v.begin(), v.end(), s) != v.end(); };
  Args a;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& t = args[i];
    if (!t.starts_with("--")) {
      a.positional.push_back(t);
      continue;
    }
    const std::string name = t.substr(2);
    if (in(spec.flags, name)) {
      a.flags.insert(name);
    } else if (in(spec.values, name) || in(spec.repeated, name)) {
      if (i + 1 >= args.size()) return std::unexpected(make_error(ExitCode::usage, t + " needs a value"));
      auto& slot = a.values[name];
      if (in(spec.values, name)) slot.clear();
      slot.push_back(args[++i]);
    } else {
      return std::unexpected(make_error(ExitCode::usage, "unknown option '" + t + "'"));
    }
  }
  if (a.positional.size() < spec.min_positional || a.positional.size() > spec.max_positional)
    return std::unexpected(make_error(ExitCode::usage, "wrong number of arguments"));
  return a;
}

std::expected<uint64_t, TuneError> parse_uint(std::string_view option, std::string_view text, uint64_t lo, uint64_t hi) {
  uint64_t v = 0;
  const auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
  if (ec != std::errc() || p != text.data() + text.size() || v < lo || v > hi)
    return std::unexpected(make_error(ExitCode::usage, "--" + std::string(option) + " expects an integer in [" +
                                                           std::to_string(lo) + ", " + std::to_string(hi) + "]"));
  return v;
}

std::expected<double, TuneError> parse_number(std::string_view option, std::string_view text, double lo, double hi) {
  double v = 0;
  const auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
  if (ec != std::errc() || p != text.data() + text.size() || !(v >= lo && v <= hi))  // also rejects NaN
    return std::unexpected(make_error(ExitCode::usage, "--" + std::string(option) + " expects a number in [" +
                                                           json::format_double_round_trip(lo) + ", " +
                                                           json::format_double_round_trip(hi) + "]"));
  return v;
}

std::expected<uint64_t, TuneError> uint_option(const Args& a, std::string_view option, uint64_t fallback, uint64_t lo,
                                               uint64_t hi) {
  const std::string* v = a.value(option);
  return v ? parse_uint(option, *v, lo, hi) : std::expected<uint64_t, TuneError>(fallback);
}

// ---- environment --------------------------------------------------------------------------------------------------
namespace {

// Retries failed writes and removals. vi::fs::atomic_write replaces through ReplaceFileW, which fails with
// ERROR_UNABLE_TO_REMOVE_REPLACED (1175) or a sharing violation while another process briefly holds the target open:
// observed on this machine during sweeps, most likely Defender's real-time scan of the file vi_tune just wrote.
// atomic_write already retries those two errors for about 2 s per call; this layer adds ~3 s of backoff for every
// error and covers remove(), so a target held throughout gives up after about 20 s. Both operations are idempotent
// and a failed call leaves nothing that a repeat cannot finish (fs.h lists the cases), so retrying is safe.
class RetryingFileSystem final : public IFileSystem {
 public:
  RetryingFileSystem(std::shared_ptr<IFileSystem> inner, std::shared_ptr<IClock> clock)
      : inner_(std::move(inner)), clock_(std::move(clock)) {}
  std::expected<std::string, std::string> read(const std::filesystem::path& p) override { return inner_->read(p); }
  std::expected<void, std::string> write_atomic(const std::filesystem::path& p, std::string_view bytes) override {
    return retry([&] { return inner_->write_atomic(p, bytes); });
  }
  std::expected<void, std::string> remove(const std::filesystem::path& p) override {
    return retry([&] { return inner_->remove(p); });
  }
  bool exists(const std::filesystem::path& p) override { return inner_->exists(p); }
  std::expected<void, std::string> create_directories(const std::filesystem::path& p) override {
    return inner_->create_directories(p);
  }
  std::expected<std::vector<FileEntry>, std::string> list_files(const std::filesystem::path& root, size_t max_depth,
                                                                size_t max_files) override {
    return inner_->list_files(root, max_depth, max_files);
  }
  bool is_under_onedrive(const std::filesystem::path& p) override { return inner_->is_under_onedrive(p); }

 private:
  template <class F>
  std::expected<void, std::string> retry(F&& op) {
    auto r = op();
    for (uint32_t delay_ms = 25; !r && delay_ms <= 1600; delay_ms *= 2) {
      clock_->sleep_ms(delay_ms);
      r = op();
    }
    return r;
  }
  std::shared_ptr<IFileSystem> inner_;
  std::shared_ptr<IClock> clock_;
};

}  // namespace

std::expected<std::unique_ptr<Env>, TuneError> open_env(Context& ctx, bool with_journal) {
  auto e = std::make_unique<Env>(ctx);
  const Backends& b = ctx.backends;
  Services& s = e->s;
  s.clock = b.clock ? b.clock : real_clock();
  s.fs = std::make_shared<RetryingFileSystem>(b.fs ? b.fs : real_file_system(), s.clock);
  s.launcher = b.launcher ? b.launcher : real_process_launcher();
  s.elevation = b.elevation ? b.elevation : real_elevation_probe();
  s.capture = b.capture ? b.capture : real_capture_factory();
  s.telemetry = b.telemetry ? b.telemetry : real_telemetry();
  s.prompt = ctx.console;
  s.calibration = b.calibration ? b.calibration : real_calibration();
  s.paths = system_path_context(ctx.bin_dir);
  s.backup_dir = default_backup_dir();
  if (with_journal) {
    try {
      e->journal = std::make_unique<UndoJournal>();
    } catch (const std::exception& ex) {
      return std::unexpected(make_error(ExitCode::failure, std::string("cannot open the undo journal (is another vi_tune "
                                                                       "running?): ") + ex.what()));
    }
    if (e->journal->torn_tail())
      e->err() << "note: the undo journal ended in a torn line (a crash during a record): it described a change that "
                  "never happened and is ignored\n";
    register_restorers(*e->journal, s.fs, b.power_api ? b.power_api : procctl::system_power_api());
    s.journal = e->journal.get();
    s.procctl = b.procctl ? b.procctl(*e->journal) : real_proc_ctl(*e->journal);
  }
  return e;
}

int report_error(Context& ctx, const TuneError& e) {
  *ctx.err << "vi_tune: " << to_string(e) << "\n";
  return static_cast<int>(e.exit);
}

void print_json(std::ostream& os, const Value& v) { os << dump_canonical(v); }

std::expected<GameManifest, TuneError> load_game(Env& e, std::string_view id, std::vector<std::string>& notes) {
  auto m = load_manifest(*e.s.fs, e.ctx.games_dir, id);
  if (!m) return m;
  if (!m->knobs_from) return m;
  if (is_elevated(e.s)) {
    notes.push_back("the knobs of '" + m->id + "' come from its executable (knobs_from), which vi_tune never runs while "
                    "the token is elevated (or its elevation is unknown): run vi_tune unelevated");
    return m;
  }
  auto n = load_knobs_from(*m, *e.s.launcher, e.s.paths);
  if (!n) return std::unexpected(n.error());
  notes.insert(notes.end(), n->begin(), n->end());
  return m;
}

std::vector<std::string> list_game_ids(Env& e) {
  std::vector<std::string> ids;
  auto files = e.s.fs->list_files(e.ctx.games_dir, 1, 1000);
  if (!files) return ids;
  for (const FileEntry& f : *files) {
    const std::string name = vi::to_utf8(f.path.filename().wstring());
    if (!name.ends_with(".json") || name.ends_with(".local.json") || name.starts_with("_")) continue;
    ids.push_back(name.substr(0, name.size() - 5));
  }
  std::sort(ids.begin(), ids.end());
  return ids;
}

std::string journal_entry_label(const JournalEntry& e) {
  if (e.kind == kJournalKindSettingsFile)
    return vi::to_utf8(std::filesystem::path(vi::to_wide(e.key)).filename().wstring());
  return e.key;
}

// ---- run specs ----------------------------------------------------------------------------------------------------
const std::vector<std::string_view> kRunSpecValues = {"launch-mode", "frames", "seconds", "warmup",
                                                      "capture",     "power-mode", "cooldown"};
const std::vector<std::string_view> kRunSpecRepeated = {"proc"};
const std::vector<std::string_view> kRunSpecFlags = {"shape"};

std::expected<RunSpec, TuneError> base_spec(const GameManifest& m, const Args& a) {
  RunSpec r;
  r.game = m.id;
  if (const std::string* l = a.value("launch-mode")) r.launch_mode = *l;
  const bool frames = m.benchmark.kind == BenchmarkKind::Cli && m.benchmark.measure_unit == "frames";
  if (frames && a.given("seconds"))
    return std::unexpected(make_error(ExitCode::usage, m.id + " runs a fixed-work benchmark: use --frames, not --seconds"));
  if (!frames && a.given("frames"))
    return std::unexpected(make_error(ExitCode::usage, m.id + " is measured over time: use --seconds, not --frames"));
  auto measure = frames ? uint_option(a, "frames", kDefaultFrames, 1, 10'000'000)
                        : uint_option(a, "seconds", kDefaultSeconds, 1, 86'400);
  if (!measure) return std::unexpected(measure.error());
  auto warmup = uint_option(a, "warmup", frames ? kDefaultWarmupFrames : kDefaultWarmupSeconds, 0, 1'000'000);
  if (!warmup) return std::unexpected(warmup.error());
  r.measure = static_cast<uint32_t>(*measure);
  r.warmup = static_cast<uint32_t>(*warmup);
  if (const std::string* c = a.value("capture")) {
    if (*c != "auto" && *c != "etw" && *c != "inproc")
      return std::unexpected(make_error(ExitCode::usage, "--capture must be auto, etw or inproc"));
    r.capture = *c;
  }
  auto cooldown = uint_option(a, "cooldown", r.cooldown_max_s, 0, 3600);
  if (!cooldown) return std::unexpected(cooldown.error());
  r.cooldown_max_s = static_cast<uint32_t>(*cooldown);
  Value proc = Value::object();
  for (const std::string& kv : a.all("proc")) {
    const size_t eq = kv.find('=');
    if (eq == std::string::npos || eq == 0) return std::unexpected(make_error(ExitCode::usage, "--proc expects key=value"));
    const std::string key = kv.substr(0, eq), val = kv.substr(eq + 1);
    if (key == "memory_priority") {
      auto u = parse_uint("proc memory_priority", val, 0, 5);
      if (!u) return std::unexpected(u.error());
      proc[key] = *u;
    } else {
      proc[key] = val;
    }
  }
  auto pk = ProcKnobs::from_json(proc);
  if (!pk) return std::unexpected(make_error(ExitCode::usage, "--proc: " + pk.error()));
  r.proc_knobs = std::move(*pk);
  r.shape_background = a.has("shape");
  if (const std::string* pm = a.value("power-mode")) {
    r.power_mode = parse_power_mode(*pm);
    if (!r.power_mode)
      return std::unexpected(make_error(ExitCode::usage, "--power-mode must be best_efficiency, balanced or best_performance"));
  }
  return r;
}

std::optional<procctl::PowerMode> parse_power_mode(std::string_view text) {
  for (auto mode : {procctl::PowerMode::BestEfficiency, procctl::PowerMode::Balanced, procctl::PowerMode::BestPerformance})
    if (text == procctl::to_string(mode)) return mode;
  return std::nullopt;
}

std::expected<SettingsDelta, TuneError> settings_from_args(const GameManifest& m, const Args& a) {
  SettingsDelta d;
  for (const std::string& kv : a.all("set")) {
    const size_t eq = kv.find('=');
    if (eq == std::string::npos || eq == 0) return std::unexpected(make_error(ExitCode::usage, "--set expects knob=value"));
    const std::string name = kv.substr(0, eq);
    const Knob* k = m.find_knob(name);
    if (!k) return std::unexpected(make_error(ExitCode::usage, "unknown knob '" + name + "' (vi_tune games show " + m.id + ")"));
    auto v = parse_knob_value(*k, std::string_view(kv).substr(eq + 1));
    if (!v) return std::unexpected(make_error(ExitCode::usage, "knob '" + name + "': " + v.error()));
    d.emplace_back(name, std::move(*v));
  }
  if (auto v = validate_delta(m, d); !v) return std::unexpected(v.error());
  return d;
}

// ---- statistical power --------------------------------------------------------------------------------------------
uint32_t required_blocks(uint32_t candidates, double alpha) {
  uint32_t n = kMinBlocks;
  while (n < 64 && static_cast<double>(std::max<uint32_t>(candidates, 1)) * std::ldexp(2.0, -static_cast<int>(n)) > alpha) ++n;
  return n;
}

Power power_of(uint32_t blocks, uint32_t candidates, double alpha) {
  Power p;
  p.blocks = blocks;
  p.candidates = candidates;
  p.required_blocks = required_blocks(candidates, alpha);
  p.min_sign_flip_p = std::min(1.0, std::ldexp(2.0, -static_cast<int>(blocks)));
  p.min_holm_p = std::min(1.0, static_cast<double>(candidates) * p.min_sign_flip_p);
  p.can_reach_alpha = candidates > 0 && p.min_holm_p <= alpha;
  return p;
}

std::string Power::status() const {
  if (candidates == 0) return "no comparison";
  return can_reach_alpha ? "ok" : "insufficient power";
}

Value Power::to_json() const {
  Value o = Value::object();
  o["blocks"] = blocks;
  o["candidates"] = candidates;
  o["required_blocks"] = required_blocks;
  o["min_sign_flip_p"] = min_sign_flip_p;
  o["min_holm_p"] = min_holm_p;
  o["can_reach_alpha"] = can_reach_alpha;
  o["status"] = status();
  return o;
}

std::string Power::describe() const {
  std::ostringstream os;
  if (candidates == 0) return "statistics: no candidate differs from the baseline (no comparison)";
  os << "statistics: " << candidates << " candidate(s) x " << blocks << " paired block(s): smallest sign-flip p = 2/2^"
     << blocks << " = " << min_sign_flip_p << ", smallest Holm-adjusted p = " << min_holm_p << " (alpha " << kAlpha
     << ") -> " << (can_reach_alpha ? "can" : "CANNOT") << " reach alpha";
  if (!can_reach_alpha)
    os << "\nINSUFFICIENT POWER: " << required_blocks << " blocks are needed for " << candidates
       << " candidate(s); results will be marked \"insufficient power\"";
  return os.str();
}

uint32_t paired_candidates(const SweepPlan& plan) {
  const auto k = static_cast<uint32_t>(std::count_if(plan.configs.begin(), plan.configs.end(),
                                                     [](const ConfigSpec& c) { return !c.baseline; }));
  if (plan.kind != PlanKind::Halving) return k;
  return k == 0 ? 0 : std::max<uint32_t>(1, (k + 2) / 3);  // halving keeps the top third (planner.h)
}

// ---- games --------------------------------------------------------------------------------------------------------
int cmd_games(Context& ctx, std::span<const std::string> args) {
  auto a = parse_args(args, {{"json"}, {}, {}, 1, 2});
  if (!a) return report_error(ctx, a.error());
  auto env = open_env(ctx, false);
  if (!env) return report_error(ctx, env.error());
  Env& e = **env;
  const std::string& sub = a->positional[0];
  if (sub == "list" && a->positional.size() == 1) {
    Value list = Value::array();
    for (const std::string& id : list_game_ids(e)) {
      Value g = Value::object();
      g["id"] = id;
      if (auto m = load_manifest(*e.s.fs, ctx.games_dir, id)) {
        g["display_name"] = m->display_name;
        g["learned_overlay"] = m->overlay_applied;
        g["knobs_from"] = m->knobs_from.has_value();
        g["writable_knobs"] = static_cast<uint64_t>(m->writable_knob_count());
        g["process_known"] = !m->process_match.image_names.empty();
      } else {
        g["error"] = to_string(m.error());
      }
      list.push(std::move(g));
    }
    if (a->has("json")) {
      print_json(e.out(), list);
    } else {
      for (const Value& g : *list.as_array()) {
        e.out() << *g.find("id")->as_string();
        if (const Value* err = g.find("error")) {
          e.out() << "  INVALID: " << *err->as_string() << "\n";
          continue;
        }
        e.out() << "  " << *g.find("display_name")->as_string() << "  (writable knobs: " << g.find("writable_knobs")->dump(0)
                << (g.find("knobs_from")->as_bool() == std::optional<bool>(true) ? " + from its schema" : "")
                << (g.find("learned_overlay")->as_bool() == std::optional<bool>(true) ? ", learned overlay" : "")
                << (g.find("process_known")->as_bool() == std::optional<bool>(true) ? "" : ", process unknown: learn it")
                << ")\n";
      }
    }
    return 0;
  }
  if (sub != "show" || a->positional.size() != 2)
    return report_error(ctx, make_error(ExitCode::usage, "usage: vi_tune games list | games show <id> [--json]"));
  std::vector<std::string> notes;
  auto m = load_game(e, a->positional[1], notes);
  if (!m) return report_error(ctx, m.error());
  // The merged manifest with the provenance of every knob (to_json carries it per knob and per file).
  Value doc = to_json(*m);
  Value n = Value::array();
  for (const std::string& s : notes) n.push(s);
  doc["notes"] = std::move(n);
  if (a->has("json")) {
    print_json(e.out(), doc);
    return 0;
  }
  e.out() << m->display_name << " [" << m->id << "]" << (m->overlay_applied ? " + learned overlay" : "") << "\n";
  e.out() << "  anti-cheat: " << m->anti_cheat.vendor << (m->anti_cheat.kernel ? " (kernel)" : "")
          << "; process tier cap " << procctl::to_string(m->anti_cheat.max_tier) << "\n";
  for (const LaunchMode& l : m->launch_modes)
    e.out() << "  launch mode " << l.name << ": " << to_string(l.kind) << (l.is_default ? " (default)" : "") << "\n";
  e.out() << "  benchmark: " << to_string(m->benchmark.kind) << ", measured in " << m->benchmark.measure_unit;
  if (m->benchmark.kind == BenchmarkKind::Cli && m->benchmark.measure_unit == "frames")
    e.out() << "; ETW frame window: " << m->benchmark.window << " (benchmark.window)\n";
  else
    e.out() << " (a timed window: benchmark.window does not apply)\n";
  for (const SettingsFile& f : m->settings_files)
    e.out() << "  settings file " << f.role << ": " << to_string(f.format) << ", provenance " << to_string(f.provenance) << "\n";
  for (const Knob& k : m->knobs) {
    e.out() << "  knob " << k.name << " [" << to_string(k.provenance) << (writable(k.provenance) ? ", writable" : ", read-only")
            << "] ";
    if (k.range) e.out() << to_string(k.type) << " " << k.range->first << ".." << k.range->second;
    else {
      e.out() << "{";
      for (size_t i = 0; i < k.values.size(); ++i) e.out() << (i ? ", " : "") << k.values[i].dump(0);
      e.out() << "}";
    }
    if (!k.default_value.is_null()) e.out() << " default " << k.default_value.dump(0);
    e.out() << "\n";
  }
  for (const std::string& s : notes) e.out() << "  note: " << s << "\n";
  return 0;
}

// ---- dispatch -----------------------------------------------------------------------------------------------------
std::string usage() {
  return "usage: vi_tune [--games-dir DIR] <command> ...      (DIR replaces config/games)\n"
         "  doctor [--json] [--strict] [--capture etw|inproc|auto]   readiness report with fix-it text\n"
         "  games list | games show <id> [--json]                    manifests, overlays and knob provenance\n"
         "  plan <game> [--set k=v]... [--knob k=v1,v2]... [--plan ofat|grid|halving] [--reps N] [--shape]\n"
         "       [--power-mode M] [--dry-run] [--json]               exact byte diff + sweep plan; applies nothing\n"
         "       (plan is always a dry run: --dry-run is accepted and changes nothing)\n"
         "  run <game> [--set k=v]... [--proc k=v]... [--frames N | --seconds S] [--warmup N]\n"
         "       [--capture auto|etw|inproc] [--launch-mode L] [--shape] [--power-mode M] [--out DIR] [--json]\n"
         "  sweep <game> --plan ofat|grid|halving --knob k=v1,v2... [--reps N] [--budget-min M]\n"
         "       [--objective smoothness|latency|efficiency|cadence_lock] [--capture auto|etw|inproc] [--frames N]\n"
         "       [--seed S] [--latency-limit-ms X] [--out DIR | --resume DIR] [--json] ...\n"
         "  report <dir> [--json]                                    regenerate report.json/.md/results.csv\n"
         "  recover [--dry-run] [--discard ID]                       restore every pending undo-journal entry\n"
         "  learn <game> [--root DIR]... [--observe-seconds S]       read-only: proposes <game>.local.json\n"
         "exit codes: 0 ok, 1 failure, 2 usage, 3 game running, 4 manifest invalid, 5 capture unavailable,\n"
         "            6 pending journal (run `vi_tune recover`), 7 elevated launch refused, 8 all runs invalid\n";
}

int run(const std::vector<std::string>& args, Context& ctx) {
  if (args.empty() || args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
    (args.empty() ? *ctx.err : *ctx.out) << usage();
    return args.empty() ? static_cast<int>(ExitCode::usage) : 0;
  }
  const std::string& cmd = args[0];
  const std::span<const std::string> rest(args.data() + 1, args.size() - 1);
  try {
    if (cmd == "doctor") return cmd_doctor(ctx, rest);
    if (cmd == "games") return cmd_games(ctx, rest);
    if (cmd == "plan") return cmd_plan(ctx, rest);
    if (cmd == "run") return cmd_run(ctx, rest);
    if (cmd == "sweep") return cmd_sweep(ctx, rest);
    if (cmd == "report") return cmd_report(ctx, rest);
    if (cmd == "recover") return cmd_recover(ctx, rest);
    if (cmd == "learn") return cmd_learn(ctx, rest);
  } catch (const std::exception& ex) {
    return report_error(ctx, make_error(ExitCode::failure, std::string("internal error: ") + ex.what()));
  }
  *ctx.err << "vi_tune: unknown command '" << cmd << "'\n" << usage();
  return static_cast<int>(ExitCode::usage);
}

}  // namespace vi::tune::cli
