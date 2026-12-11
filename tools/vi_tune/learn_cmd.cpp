// vi_tune learn: interactive and read-only (docs/PHASE1_DESIGN.md "tune_cli" learn, "tune_core" (e)).
//   1. ProcessObserver: the owner starts the game from its platform launcher while vi_tune watches; the owner picks the
//      right process among the new foreground / presenting ones.
//   2. SettingsDiff: snapshot the settings folder, the owner changes ONE setting in the game and quits, vi_tune diffs
//      and the owner names the knob; repeat.
//   3. The proposal is written to config/games/<id>.local.json (git-ignored) with provenance observed-on-this-machine,
//      after the owner confirms. Game files are only ever read.
#include <algorithm>

#include "commands.h"
#include "vi/core/win.h"
#include "vi/tune/learn.h"

namespace vi::tune::cli {

using json::Value;

namespace {

bool valid_knob_name(std::string_view s) {
  return !s.empty() && s.size() <= 64 &&
         std::all_of(s.begin(), s.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}

std::optional<size_t> pick(OwnerConsole& con, const std::string& question, size_t count) {
  const auto a = con.ask(question);
  if (!a || a->empty()) return std::nullopt;
  auto n = parse_uint("choice", *a, 1, count);
  if (!n) return std::nullopt;
  return static_cast<size_t>(*n - 1);
}

// Asks for the role of a file that no known settings file is. Overlays merge settings files by role, so a role that
// already names another file would silently move that file's knobs into this one: it is refused and asked again.
// nullopt when the owner gives no role (no answer, or an empty one while "primary" names another file).
std::optional<std::string> ask_new_role(OwnerConsole& con, std::ostream& err,
                                        const std::vector<KnownSettingsFile>& known) {
  auto owner_of = [&](std::string_view role) {
    return std::find_if(known.begin(), known.end(), [&](const KnownSettingsFile& k) { return k.role == role; });
  };
  std::string in_use;
  for (auto it = known.begin(); it != known.end(); ++it)
    if (owner_of(it->role) == it) in_use += (in_use.empty() ? "" : ", ") + it->role;
  const bool primary_free = owner_of("primary") == known.end();
  const std::string question = "Settings file role (" +
                               (in_use.empty() ? std::string() : "roles of other files: " + in_use + "; ") +
                               (primary_free ? "empty = primary" : "empty = skip this step") + ")";
  while (true) {
    const auto a = con.ask(question);
    if (!a || (a->empty() && !primary_free)) return std::nullopt;
    const std::string role = a->empty() ? "primary" : *a;
    const auto taken = owner_of(role);
    if (taken == known.end()) return role;
    err << "vi_tune: role '" << role << "' already names "
        << vi::to_utf8(std::filesystem::path(vi::to_wide(taken->path)).filename().wstring())
        << ": a role names one settings file, so give this file another role\n";
  }
}

void print_diff(std::ostream& o, size_t i, const FileDiff& d) {
  o << "  " << (i + 1) << ". " << vi::to_utf8(d.path.filename().wstring()) << ": " << d.kind << " (" << d.format << ")\n";
  for (const xml::AttrChange& c : d.xml_changes)
    o << "       <" << c.local_name << "> #" << c.occurrence << " " << c.attribute << ": "
      << (c.old_value ? "\"" + *c.old_value + "\"" : std::string("(absent)")) << " -> "
      << (c.new_value ? "\"" + *c.new_value + "\"" : std::string("(absent)")) << "\n";
  for (const JsonChange& c : d.json_changes)
    o << "       " << c.pointer << ": " << c.old_value.dump(0) << " -> " << c.new_value.dump(0) << "\n";
}

}  // namespace

int cmd_learn(Context& ctx, std::span<const std::string> args) {
  auto a = parse_args(args, {{"skip-process", "skip-settings"}, {"observe-seconds"}, {"root"}, 1, 1});
  if (!a) return report_error(ctx, a.error());
  if (!ctx.console) return report_error(ctx, make_error(ExitCode::usage, "learn mode needs the owner at the console"));
  OwnerConsole& con = *ctx.console;
  double seconds = 30;
  if (const std::string* s = a->value("observe-seconds")) {
    auto v = parse_number("observe-seconds", *s, 1, 600);
    if (!v) return report_error(ctx, v.error());
    seconds = *v;
  }
  // The journal is opened only because the process backend is built on it; learn mode records nothing.
  auto env = open_env(ctx, true);
  if (!env) return report_error(ctx, env.error());
  Env& e = **env;
  auto m = load_manifest(*e.s.fs, ctx.games_dir, a->positional[0]);
  if (!m) return report_error(ctx, m.error());
  if (m->learnable.empty())
    return report_error(ctx, make_error(ExitCode::usage, "'" + m->id + "' has no learnable fields: nothing to learn"));
  con.info("Learn mode for " + m->display_name + ". It is read-only: vi_tune never writes a game file; it proposes " +
           m->id + ".local.json (git-ignored) and writes it only after you confirm.");

  Value overlay = Value::object();
  // ---- 1. the game's process ----
  if (!a->has("skip-process")) {
    ProcessObserver obs(e.s);
    obs.baseline();
    if (con.confirm("After you confirm, vi_tune watches for " + json::format_double_round_trip(seconds) +
                    " s: start the game from its platform launcher now and keep it in the foreground. Ready?")) {
      ObserveConfig oc;
      oc.seconds = seconds;
      const auto cands = obs.observe(oc);
      if (cands.empty()) {
        con.info("no new process came to the foreground or presented frames: process step skipped");
      } else {
        e.out() << "new processes (best first):\n";
        for (size_t i = 0; i < cands.size(); ++i) {
          const ProcessObservation& c = cands[i];
          e.out() << "  " << (i + 1) << ". " << vi::to_utf8(c.entry.image_name)
                  << (c.details.file_version.empty() ? "" : " " + c.details.file_version)
                  << (c.came_to_foreground ? ", foreground" : "") << (c.presented_frames ? ", presented frames" : "");
          if (!c.launcher_chain.empty()) {
            e.out() << ", started by";
            for (const ProcessEntry& p : c.launcher_chain) e.out() << " " << vi::to_utf8(p.image_name);
          }
          e.out() << "\n";
        }
        if (auto i = pick(con, "Which number is the game? (empty = none)", cands.size()))
          overlay = combine_overlays(overlay, overlay_for_process(m->id, cands[*i]));
      }
    }
  }

  // ---- 2. settings, one knob per step ----
  if (!a->has("skip-settings")) {
    std::vector<std::filesystem::path> roots;
    std::vector<std::string> root_args = a->all("root");
    if (root_args.empty())
      if (auto r = con.ask("Folder that holds the game's settings ({KNOWNFOLDER:Documents}/... allowed; empty = skip)"); r && !r->empty())
        root_args.push_back(*r);
    for (const std::string& r : root_args) {
      auto p = expand_path(r, e.s.paths);
      if (!p) return report_error(ctx, make_error(ExitCode::usage, "--root: " + p.error()));
      roots.push_back(std::move(*p));
    }
    while (!roots.empty()) {
      const DirSnapshot before = snapshot_roots(*e.s.fs, roots);
      con.info(std::to_string(before.files.size()) + " file(s) snapshotted (read-only)" +
               (before.truncated ? "; the snapshot was truncated: point at a narrower folder" : ""));
      if (!con.confirm("In the game change exactly ONE setting, apply it and quit the game. Done?")) break;
      const auto diffs = diff_snapshots(before, snapshot_roots(*e.s.fs, roots));
      std::vector<const FileDiff*> changed;
      for (const FileDiff& d : diffs)
        if (d.kind == "changed" && (!d.xml_changes.empty() || !d.json_changes.empty())) changed.push_back(&d);
      e.out() << diffs.size() << " file(s) differ:\n";
      for (size_t i = 0; i < diffs.size(); ++i) print_diff(e.out(), i, diffs[i]);
      const FileDiff* chosen = changed.size() == 1 ? changed.front() : nullptr;
      if (changed.size() > 1)
        if (auto i = pick(con, "Several files changed: which number holds the setting? (empty = retry)", diffs.size()))
          chosen = &diffs[*i];
      if (!chosen) {
        con.info("no single settings change to learn from in this step");
      } else {
        const auto name = con.ask("Name this knob ([a-z0-9_], empty = skip this step)");
        if (name && valid_knob_name(*name)) {
          const auto known = known_settings_files(*m, overlay);
          std::optional<std::string> role = role_of_file(known, chosen->path, e.s.paths);
          if (role) con.info("this file is settings file '" + *role + "' already: the knob goes into it");
          else role = ask_new_role(con, e.err(), known);
          if (!role) {
            e.err() << "vi_tune: no settings file role given: step skipped\n";
          } else if (auto ov = overlay_for_knob(m->id, *name, *role, *chosen, e.s.paths)) {
            overlay = combine_overlays(overlay, *ov);
          } else {
            e.err() << "vi_tune: " << to_string(ov.error()) << "\n";
          }
        } else if (name && !name->empty()) {
          e.err() << "vi_tune: knob names use [a-z0-9_] (1-64 characters): step skipped\n";
        }
      }
      if (!con.confirm("Learn another setting?")) break;
    }
  }

  // ---- 3. the proposal ----
  if (overlay.as_object()->empty()) {
    e.out() << "nothing learned: no overlay written\n";
    return 0;
  }
  overlay["schema"] = kManifestSchema;
  overlay["id"] = m->id;
  e.out() << "proposed " << m->id << ".local.json (merged with any existing overlay):\n" << dump_canonical(overlay);
  if (!con.confirm("Write " + m->id + ".local.json? (git-ignored; no game file is touched)")) {
    e.out() << "not written\n";
    return 0;
  }
  if (auto w = write_overlay(*e.s.fs, ctx.games_dir, m->id, overlay); !w) return report_error(ctx, w.error());
  e.out() << "written: " << m->id << ".local.json (provenance observed-on-this-machine)\n";
  return 0;
}

}  // namespace vi::tune::cli
