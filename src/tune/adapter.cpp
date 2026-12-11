// Generic manifest-driven game adapter (see vi/tune/adapter.h).
#include "vi/tune/adapter.h"

#include <map>
#include <mutex>

#include "tune_util.h"
#include "vi/core/win.h"
#include "vi/procctl/launch.h"
#include "vi/procctl/power_mode.h"

namespace vi::tune {

bool is_elevated(const Services& s) {
  if (!s.elevation) return true;
  auto e = s.elevation->is_elevated();
  return !e || *e;  // fail closed
}

void register_restorers(UndoJournal& journal, std::shared_ptr<IFileSystem> fs,
                        std::shared_ptr<procctl::PowerApi> power_api) {
  register_settings_file_restorer(journal, std::move(fs));
  procctl::register_process_state_restorer(journal);
  procctl::register_power_mode_restorer(journal, std::move(power_api));
}

json::Value ProbeResult::to_json() const {
  json::Value o = json::Value::object();
  o["launchable"] = launchable;
  json::Value n = json::Value::array();
  for (const std::string& s : notes) n.push(s);
  o["notes"] = std::move(n);
  o["settings_files"] = settings_files.clone();
  o["install"] = install.clone();
  o["knobs"] = static_cast<uint64_t>(knobs);
  o["writable_knobs"] = static_cast<uint64_t>(writable_knobs);
  return o;
}

namespace {
std::mutex g_parsers_mutex;
std::map<std::string, ResultParser, std::less<>>& parsers() {
  static std::map<std::string, ResultParser, std::less<>> p;
  return p;
}
}  // namespace

void register_result_parser(std::string name, ResultParser fn) {
  std::lock_guard lock(g_parsers_mutex);
  parsers()[std::move(name)] = std::move(fn);
}

const ResultParser* find_result_parser(std::string_view name) {
  std::lock_guard lock(g_parsers_mutex);
  auto it = parsers().find(name);
  return it == parsers().end() ? nullptr : &it->second;
}

std::wstring quote_arg(std::wstring_view arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) return std::wstring(arg);
  std::wstring out = L"\"";
  size_t backslashes = 0;
  for (wchar_t c : arg) {
    if (c == L'\\') {
      ++backslashes;
      continue;
    }
    if (c == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
    } else {
      out.append(backslashes, L'\\');
      out.push_back(c);
    }
    backslashes = 0;
  }
  out.append(backslashes * 2, L'\\');
  out.push_back(L'"');
  return out;
}

ManifestAdapter::ManifestAdapter(Services& services, GameManifest manifest) : s_(services), m_(std::move(manifest)) {}

ProbeResult ManifestAdapter::probe() {
  ProbeResult r;
  r.knobs = m_.knobs.size();
  r.writable_knobs = m_.writable_knob_count();
  r.settings_files = json::Value::array();
  for (const SettingsFile& f : m_.settings_files) {
    json::Value e = json::Value::object();
    e["role"] = f.role;
    e["provenance"] = to_string(f.provenance);
    auto p = expand_path(f.path, s_.paths);
    if (p) {
      e["file_name"] = vi::to_utf8(p->filename().wstring());
      e["exists"] = s_.fs->exists(*p);
      e["on_onedrive"] = s_.fs->is_under_onedrive(*p);
    } else {
      e["error"] = p.error();
    }
    r.settings_files.push(std::move(e));
  }
  // Install discovery: file rules are checked (exists / missing); store ids are reported, never resolved here.
  r.install = json::Value::array();
  for (const InstallRule& rule : m_.install_discovery) {
    json::Value e = json::Value::object();
    e["kind"] = rule.kind;
    e["provenance"] = to_string(rule.provenance);
    if (rule.kind == "steam_app") {
      e["app_id"] = rule.value;
      e["found"] = json::Value();  // unknown: vi_tune does not read store libraries
    } else if (auto p = expand_path(rule.value, s_.paths)) {
      const std::string file_name = vi::to_utf8(p->filename().wstring());
      const bool found = s_.fs->exists(*p);
      e["file_name"] = file_name;
      e["found"] = found;
      if (!found) r.notes.push_back("install rule " + rule.kind + ": " + file_name + " not found");
    } else {
      e["error"] = p.error();
    }
    r.install.push(std::move(e));
  }
  for (const LaunchMode& l : m_.launch_modes) {
    if (l.kind == LaunchKind::ForbiddenForSweeps) continue;
    const bool can_find = l.kind == LaunchKind::Direct || !m_.process_match.image_names.empty();
    if (can_find) r.launchable = true;
  }
  if (m_.process_match.image_names.empty())
    r.notes.push_back("process_match is empty: run `vi_tune learn " + m_.id + "` to observe the game's process");
  if (r.writable_knobs == 0) r.notes.push_back("no writable knob: settings sweeps need learn mode (observed knobs)");
  if (m_.benchmark.kind == BenchmarkKind::None)
    r.notes.push_back("no benchmark: runs measure a fixed time window while the owner plays a repeatable route");
  return r;
}

std::vector<KnobReading> ManifestAdapter::read_settings() { return read_knobs(m_, *s_.fs, s_.paths); }

std::expected<WritePlan, TuneError> ManifestAdapter::plan(const SettingsDelta& delta) {
  return plan_settings(m_, delta, *s_.fs, s_.paths);
}

std::expected<void, TuneError> ManifestAdapter::apply(const WritePlan& plan) {
  if (!s_.journal) return std::unexpected(make_error(ExitCode::failure, "no undo journal"));
  if (txn_ && txn_->applied()) return std::unexpected(make_error(ExitCode::failure, "settings already applied"));
  txn_ = std::make_unique<SettingsTxn>(*s_.journal, s_.fs, s_.backup_dir, s_.txn_hooks);
  const auto running = matching_processes(m_, s_.procctl->snapshot());
  return txn_->apply(plan, running);
}

std::vector<DriftEntry> ManifestAdapter::verify() { return txn_ ? txn_->check_drift() : std::vector<DriftEntry>{}; }

std::expected<void, TuneError> ManifestAdapter::restore() {
  if (!txn_) return {};
  auto r = txn_->restore();
  txn_.reset();
  return r;
}

std::expected<LaunchedProcess, TuneError> ManifestAdapter::launch(const LaunchRequest& req) {
  const bool elevated = is_elevated(s_);
  auto mode = select_launch_mode(m_, req.launch_mode, elevated);
  if (!mode) return std::unexpected(mode.error());
  const LaunchMode& l = **mode;
  PathContext ctx = s_.paths;
  ctx.run_dir = req.run_dir;
  ctx.vars["frames"] = std::to_string(req.frames);
  ctx.vars["warmup_frames"] = std::to_string(req.warmup_frames);
  ctx.vars["seconds"] = std::to_string(req.seconds);

  procctl::LaunchPolicy pol;
  pol.kernel_anti_cheat = m_.anti_cheat.kernel;
  pol.journal = s_.journal;
  auto elev = s_.elevation;
  pol.elevation_probe = [elev]() -> std::expected<bool, procctl::Error> {
    if (!elev) return true;
    auto e = elev->is_elevated();
    if (!e) return std::unexpected(procctl::Error{procctl::Errc::refused, 0, e.error()});
    return *e;
  };
  std::vector<std::wstring> names;
  for (const std::string& n : m_.process_match.image_names) names.push_back(vi::to_wide(n));
  const bool anti_cheat = m_.anti_cheat.vendor != "none";

  auto find_target = [&]() -> std::expected<LaunchedProcess, TuneError> {
    if (names.empty())
      return std::unexpected(make_error(ExitCode::usage, "process_match of '" + m_.id +
                                                             "' is unknown: run `vi_tune learn " + m_.id + "` first"));
    auto p = s_.launcher->wait_for_process(names, req.find_timeout, anti_cheat);
    if (!p) return std::unexpected(make_error(ExitCode::failure, "the game process did not appear: " + procctl::to_string(p.error())));
    return std::move(*p);
  };

  switch (l.kind) {
    case LaunchKind::Direct: {
      auto exe = expand_path(l.exe, ctx);
      if (!exe) return std::unexpected(make_error(ExitCode::manifest_invalid, "launch exe: " + exe.error()));
      std::wstring args;
      for (const std::string& a : l.args) {
        auto e = expand_template(a, ctx);
        if (!e) return std::unexpected(make_error(ExitCode::manifest_invalid, "launch args: " + e.error()));
        if (!args.empty()) args += L' ';
        args += quote_arg(vi::to_wide(*e));
      }
      auto r = s_.launcher->launch_direct(*exe, args, exe->parent_path(), req.pre_resume, pol);
      if (!r) {
        const ExitCode code = r.error().code == procctl::Errc::refused ? ExitCode::elevated_launch : ExitCode::failure;
        return std::unexpected(make_error(code, "direct launch failed: " + procctl::to_string(r.error())));
      }
      // The child is the target unless the manifest names a different image (a launcher that spawns the game).
      bool child_is_target = m_.process_match.fallback == "launched_process";
      const std::wstring child_image = detail::lower(r->identity.image_name);
      for (const std::wstring& n : names)
        if (detail::lower(n) == child_image) child_is_target = true;
      if (child_is_target) return std::move(*r);
      return find_target();
    }
    case LaunchKind::Uri: {
      auto uri = expand_template(l.uri, ctx);
      if (!uri) return std::unexpected(make_error(ExitCode::manifest_invalid, "launch uri: " + uri.error()));
      if (auto u = s_.launcher->launch_uri(vi::to_wide(*uri), pol); !u) {
        const ExitCode code = u.error().code == procctl::Errc::refused ? ExitCode::elevated_launch : ExitCode::failure;
        return std::unexpected(make_error(code, "platform launch failed: " + procctl::to_string(u.error())));
      }
      return find_target();
    }
    case LaunchKind::Manual: {
      std::string msg = "Start " + m_.display_name + " now from its platform launcher";
      if (!l.note.empty()) msg += " (" + l.note + ")";
      msg += ", then confirm.";
      if (!s_.prompt || !s_.prompt->confirm(msg))
        return std::unexpected(make_error(ExitCode::failure, "manual launch cancelled by the owner"));
      return find_target();
    }
    case LaunchKind::ForbiddenForSweeps: break;
  }
  return std::unexpected(make_error(ExitCode::usage, "launch mode '" + l.name + "' cannot be used"));
}

std::expected<void, TuneError> ManifestAdapter::start_benchmark(const LaunchedProcess&) {
  if (m_.benchmark.kind != BenchmarkKind::MenuOnly) return {};
  std::string msg = "Start the built-in benchmark of " + m_.display_name + " from its menu now";
  if (!m_.benchmark.note.empty()) msg += " (" + m_.benchmark.note + ")";
  msg += ", then confirm.";
  if (!s_.prompt || !s_.prompt->confirm(msg))
    return std::unexpected(make_error(ExitCode::failure, "benchmark start cancelled by the owner"));
  return {};
}

std::expected<json::Value, TuneError> ManifestAdapter::collect(const std::filesystem::path& run_dir) {
  if (m_.benchmark.result_parser.empty()) return json::Value();
  const ResultParser* p = find_result_parser(m_.benchmark.result_parser);
  if (!p) return std::unexpected(make_error(ExitCode::manifest_invalid, "result parser '" + m_.benchmark.result_parser + "' is not registered"));
  auto r = (*p)(*s_.fs, run_dir);
  if (!r) return std::unexpected(make_error(ExitCode::failure, "result parser: " + r.error()));
  return std::move(*r);
}

std::expected<void, TuneError> ManifestAdapter::shutdown(LaunchedProcess& p) {
  constexpr std::chrono::milliseconds kWaitAfterClose{30000};   // WM_CLOSE sent: the title saves and exits
  constexpr std::chrono::milliseconds kWaitAfterPrompt{120000};  // the owner was asked to quit it
  std::expected<void, TuneError> result;
  if (s_.launcher->wait_exit(p, std::chrono::milliseconds(0)) != ExitWait::Exited) {
    (void)s_.launcher->request_close(p);
    if (s_.launcher->wait_exit(p, kWaitAfterClose) != ExitWait::Exited) {
      if (s_.prompt) s_.prompt->info("Please quit " + m_.display_name + " now.");
      if (s_.launcher->wait_exit(p, kWaitAfterPrompt) != ExitWait::Exited)
        result = std::unexpected(make_error(ExitCode::failure, "the game did not exit"));
    }
  }
  s_.launcher->release(p);
  return result;
}

}  // namespace vi::tune
