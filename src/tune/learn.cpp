// Learn-mode primitives (see vi/tune/learn.h).
#include "vi/tune/learn.h"

#include <algorithm>
#include <map>
#include <set>

#include "tune_util.h"
#include "vi/core/json_read.h"
#include "vi/core/sha256.h"
#include "vi/core/win.h"
#include "vi/tune/json_pointer.h"
#include "vi/tune/report.h"

namespace vi::tune {

using json::Value;

// ---- ProcessObserver --------------------------------------------------------------------------------------------

Value ProcessObservation::to_json() const {
  Value o = Value::object();
  o["pid"] = entry.pid;
  o["image_name"] = vi::to_utf8(entry.image_name);
  o["file_version"] = details.file_version;
  o["came_to_foreground"] = came_to_foreground;
  o["presented_frames"] = presented_frames;
  Value chain = Value::array();
  for (const ProcessEntry& p : launcher_chain) chain.push(vi::to_utf8(p.image_name));
  o["launcher_chain"] = std::move(chain);
  return o;
}

ProcessObserver::ProcessObserver(Services& services) : s_(services) {}

void ProcessObserver::baseline() { base_ = s_.procctl->snapshot(); }

std::vector<ProcessObservation> ProcessObserver::observe(const ObserveConfig& cfg) {
  auto known = [&](const ProcessEntry& p) {
    return std::any_of(base_.begin(), base_.end(),
                       [&](const ProcessEntry& b) { return b.pid == p.pid && b.image_name == p.image_name; });
  };
  std::map<uint32_t, ProcessObservation> seen;
  std::vector<ProcessEntry> last;
  std::unique_ptr<ICapture> cap;
  if (cfg.capture && s_.capture && s_.capture->availability(CaptureMode::Etw).available) {
    cap = s_.capture->create(CaptureMode::Etw);
    if (cap && !cap->start({})) cap.reset();  // empty pid list = every process
  }
  const uint32_t samples = std::max<uint32_t>(1, static_cast<uint32_t>(cfg.seconds * 1000.0 / std::max<uint32_t>(1, cfg.sample_ms)));
  for (uint32_t i = 0; i < samples; ++i) {
    last = s_.procctl->snapshot();
    for (const ProcessEntry& p : last)
      if (!known(p) && !seen.contains(p.pid)) seen[p.pid].entry = p;
    if (const auto fg = s_.procctl->foreground_pid(); fg && seen.contains(*fg)) seen[*fg].came_to_foreground = true;
    s_.clock->sleep_ms(cfg.sample_ms);
  }
  if (cap) {
    cap->stop(std::nullopt);
    if (auto c = cap->collect({}); c)
      for (const capture::FrameRecord& r : c->records)
        if (r.is_app_frame)
          if (auto it = seen.find(r.process_id); it != seen.end()) it->second.presented_frames = true;
  }
  std::vector<ProcessObservation> out;
  for (auto& [pid, obs] : seen) {
    if (!obs.came_to_foreground && !obs.presented_frames) continue;
    if (auto d = s_.procctl->details(pid)) obs.details = std::move(*d);
    // Launcher chain from the Toolhelp parent links (bounded, cycle-safe).
    std::set<uint32_t> visited{pid};
    uint32_t parent = obs.entry.parent_pid;
    for (int depth = 0; depth < 8 && parent != 0 && !visited.contains(parent); ++depth) {
      visited.insert(parent);
      const auto it = std::find_if(last.begin(), last.end(), [&](const ProcessEntry& p) { return p.pid == parent; });
      if (it == last.end()) break;
      obs.launcher_chain.push_back(*it);
      parent = it->parent_pid;
    }
    out.push_back(std::move(obs));
  }
  std::stable_sort(out.begin(), out.end(), [](const ProcessObservation& a, const ProcessObservation& b) {
    const int sa = (a.came_to_foreground ? 2 : 0) + (a.presented_frames ? 1 : 0);
    const int sb = (b.came_to_foreground ? 2 : 0) + (b.presented_frames ? 1 : 0);
    return sa > sb;
  });
  return out;
}

// ---- SettingsDiff -----------------------------------------------------------------------------------------------

namespace {

void json_diff(const Value& a, const Value& b, std::vector<std::string>& path, std::vector<JsonChange>& out) {
  if (a.is_object() && b.is_object()) {
    std::set<std::string> keys;
    for (const auto& [k, v] : *a.as_object()) keys.insert(k);
    for (const auto& [k, v] : *b.as_object()) keys.insert(k);
    for (const std::string& k : keys) {
      const Value* va = a.find(k);
      const Value* vb = b.find(k);
      path.push_back(k);
      if (va && vb) json_diff(*va, *vb, path, out);
      else out.push_back({jptr::format(path), va ? va->clone() : Value(), vb ? vb->clone() : Value()});
      path.pop_back();
    }
    return;
  }
  if (!(a == b)) out.push_back({jptr::format(path), a.clone(), b.clone()});
}

std::string format_of(const std::optional<std::string>& content) {
  if (!content) return "binary";
  json::ParseOptions po;
  po.allow_bom = true;
  if (auto j = json::parse(*content, po); j && j->is_object()) return "json_pointer";
  if (auto x = xml::Document::parse(*content)) return "xml_value_attr";
  return "binary";
}

}  // namespace

DirSnapshot snapshot_roots(IFileSystem& fs, const std::vector<std::filesystem::path>& roots, const SnapshotLimits& limits) {
  DirSnapshot snap;
  for (const auto& root : roots) {
    auto files = fs.list_files(root, limits.max_depth, limits.max_files);
    if (!files) continue;
    for (const FileEntry& f : *files) {
      if (snap.files.size() >= limits.max_files) {
        snap.truncated = true;
        break;
      }
      FileSnap s;
      s.path = f.path;
      s.size = f.size;
      if (f.size <= limits.max_file_bytes) {
        if (auto bytes = fs.read(f.path)) {
          s.sha256 = vi::sha256_hex(*bytes);
          const std::wstring ext = detail::lower(f.path.extension().wstring());
          if (bytes->size() <= limits.max_content_bytes && (ext == L".xml" || ext == L".json" || ext == L".cfg" || ext == L".ini"))
            s.content = std::move(*bytes);
        }
      }
      snap.files.push_back(std::move(s));
    }
  }
  std::sort(snap.files.begin(), snap.files.end(), [](const FileSnap& a, const FileSnap& b) { return a.path < b.path; });
  return snap;
}

std::vector<FileDiff> diff_snapshots(const DirSnapshot& before, const DirSnapshot& after) {
  std::map<std::filesystem::path, const FileSnap*> b, a;
  for (const FileSnap& f : before.files) b[f.path] = &f;
  for (const FileSnap& f : after.files) a[f.path] = &f;
  std::vector<FileDiff> out;
  for (const auto& [p, fb] : b) {
    auto it = a.find(p);
    if (it == a.end()) {
      out.push_back({p, "removed", format_of(fb->content), {}, {}});
      continue;
    }
    const FileSnap* fa = it->second;
    if (fa->size == fb->size && fa->sha256 == fb->sha256 && !fa->sha256.empty()) continue;
    FileDiff d{p, "changed", format_of(fa->content), {}, {}};
    if (fb->content && fa->content) {
      if (d.format == "xml_value_attr") {
        auto xb = xml::Document::parse(*fb->content);
        auto xa = xml::Document::parse(*fa->content);
        if (xb && xa) d.xml_changes = xml::diff(*xb, *xa);
      } else if (d.format == "json_pointer") {
        json::ParseOptions po;
        po.allow_bom = true;
        auto jb = json::parse(*fb->content, po);
        auto ja = json::parse(*fa->content, po);
        if (jb && ja) {
          std::vector<std::string> path;
          json_diff(*jb, *ja, path, d.json_changes);
        }
      }
    }
    out.push_back(std::move(d));
  }
  for (const auto& [p, fa] : a)
    if (!b.contains(p)) out.push_back({p, "added", format_of(fa->content), {}, {}});
  std::sort(out.begin(), out.end(), [](const FileDiff& x, const FileDiff& y) { return x.path < y.path; });
  return out;
}

std::string templated_path(const std::filesystem::path& p, const PathContext& ctx) {
  auto under = [&](const std::optional<std::filesystem::path>& root, const char* name) -> std::optional<std::string> {
    if (!root) return std::nullopt;
    const auto rel = p.lexically_normal().lexically_relative(root->lexically_normal());
    if (rel.empty() || rel.native().starts_with(L"..")) return std::nullopt;
    return std::string("{") + name + "}/" + vi::to_utf8(rel.generic_wstring());
  };
  if (auto d = under(ctx.documents, "KNOWNFOLDER:Documents")) return *d;
  if (auto d = under(ctx.local_app_data, "KNOWNFOLDER:LocalAppData")) return *d;
  return vi::to_utf8(p.generic_wstring());
}

// ---- overlays -----------------------------------------------------------------------------------------------------

namespace {
const char* kObserved = "observed-on-this-machine";
const char* kLearnSource = "vi_tune learn mode on this machine";

bool shell_image(const std::wstring& img) {
  const std::wstring l = detail::lower(img);
  static const wchar_t* kShell[] = {L"explorer.exe", L"svchost.exe", L"services.exe", L"wininit.exe", L"winlogon.exe",
                                    L"system", L"smss.exe", L"csrss.exe", L"cmd.exe", L"conhost.exe",
                                    L"windowsterminal.exe", L"openconsole.exe", L"powershell.exe", L"pwsh.exe"};
  for (const wchar_t* s : kShell)
    if (l == s) return true;
  return false;
}
}  // namespace

Value overlay_for_process(const std::string& game_id, const ProcessObservation& obs) {
  Value o = Value::object();
  o["schema"] = kManifestSchema;
  o["id"] = game_id;
  Value pm = Value::object();
  Value names = Value::array();
  names.push(vi::to_utf8(obs.entry.image_name));
  pm["image_names"] = std::move(names);
  pm["provenance"] = kObserved;
  pm["source"] = std::string(kLearnSource) + (obs.details.file_version.empty() ? "" : " (file version " + obs.details.file_version + ")");
  pm["fallback"] = "none";
  o["process_match"] = std::move(pm);
  Value launchers = Value::array();
  for (const ProcessEntry& p : obs.launcher_chain)
    if (!shell_image(p.image_name)) launchers.push(vi::to_utf8(p.image_name));
  o["launcher_images"] = std::move(launchers);
  return o;
}

std::vector<KnownSettingsFile> known_settings_files(const GameManifest& m, const Value& session_overlay) {
  std::vector<KnownSettingsFile> out;
  for (const SettingsFile& f : m.settings_files) out.push_back({f.role, f.path});
  if (const Value* files = session_overlay.find("settings_files"); files && files->as_array())
    for (const Value& f : *files->as_array()) {
      const Value* role = f.find("role");
      const Value* path = f.find("path");
      if (role && role->as_string() && path && path->as_string())
        out.push_back({*role->as_string(), *path->as_string()});
    }
  return out;
}

std::optional<std::string> role_of_file(const std::vector<KnownSettingsFile>& known, const std::filesystem::path& file,
                                        const PathContext& ctx) {
  auto key = [](const std::filesystem::path& p) {
    std::error_code ec;
    const std::filesystem::path a = std::filesystem::absolute(p, ec);
    return detail::lower((ec ? p : a).lexically_normal().generic_wstring());
  };
  const std::wstring want = key(file);
  for (const KnownSettingsFile& k : known) {
    // A template that does not expand here (an unavailable placeholder) cannot be shown to be this file.
    if (auto p = expand_path(k.path, ctx); p && key(*p) == want) return k.role;
  }
  return std::nullopt;
}

std::expected<Value, TuneError> overlay_for_knob(const std::string& game_id, const std::string& knob_name,
                                                 const std::string& role, const FileDiff& diff, const PathContext& ctx) {
  auto bad = [](std::string m) { return std::unexpected(make_error(ExitCode::usage, std::move(m))); };
  if (diff.kind != "changed") return bad("the file was " + diff.kind + ", not changed: change ONE setting in the game");
  Value file = Value::object();
  file["role"] = role;
  file["format"] = diff.format;
  file["path"] = templated_path(diff.path, ctx);
  file["provenance"] = kObserved;
  file["source"] = kLearnSource;
  Value knob = Value::object();
  knob["file"] = role;
  knob["provenance"] = kObserved;
  knob["source"] = kLearnSource;
  if (diff.format == "xml_value_attr") {
    std::vector<const xml::AttrChange*> changed;
    for (const xml::AttrChange& c : diff.xml_changes)
      if (c.old_value && c.new_value) changed.push_back(&c);
    if (changed.size() != 1)
      return bad(std::to_string(changed.size()) + " attribute values changed: change exactly ONE setting per learn step");
    const xml::AttrChange& c = *changed.front();
    xml::Locator loc{c.local_name, c.occurrence, c.attribute};
    knob["locator"] = xml::format_locator(loc);
    Value vals = Value::array();
    vals.push(*c.old_value);
    vals.push(*c.new_value);
    knob["values"] = std::move(vals);
  } else if (diff.format == "json_pointer") {
    if (diff.json_changes.size() != 1)
      return bad(std::to_string(diff.json_changes.size()) + " JSON values changed: change exactly ONE setting per learn step");
    const JsonChange& c = diff.json_changes.front();
    if (c.old_value.is_null() || c.new_value.is_null()) return bad("the setting was added or removed, not changed");
    knob["locator"] = c.pointer;
    Value vals = Value::array();
    vals.push(c.old_value.clone());
    vals.push(c.new_value.clone());
    knob["values"] = std::move(vals);
  } else {
    return bad("binary settings file changed: binary files are snapshot / restore only (no knob can be learned)");
  }
  Value o = Value::object();
  o["schema"] = kManifestSchema;
  o["id"] = game_id;
  Value files = Value::array();
  files.push(std::move(file));
  o["settings_files"] = std::move(files);
  Value knobs = Value::object();
  knobs[knob_name] = std::move(knob);
  o["knobs"] = std::move(knobs);
  return o;
}

Value combine_overlays(const Value& a, const Value& b) {
  if (!a.is_object() || !b.is_object()) return b.clone();
  Value out = a.clone();
  for (const auto& [k, v] : *b.as_object()) {
    Value* cur = nullptr;
    for (auto& [ok, ov] : *out.mutable_object())
      if (ok == k) cur = &ov;
    if (!cur) {
      out[k] = v.clone();
      continue;
    }
    if (k == "settings_files" && cur->is_array() && v.is_array()) {
      for (const Value& f : *v.as_array()) {
        bool replaced = false;
        for (Value& e : *cur->mutable_array())
          if (e.find("role") && f.find("role") && *e.find("role") == *f.find("role")) {
            e = f.clone();
            replaced = true;
          }
        if (!replaced) cur->push(f.clone());
      }
    } else if (cur->is_object() && v.is_object()) {
      *cur = combine_overlays(*cur, v);
    } else {
      *cur = v.clone();
    }
  }
  return out;
}

std::expected<void, TuneError> write_overlay(IFileSystem& fs, const std::filesystem::path& games_dir,
                                             const std::string& game_id, const Value& overlay) {
  const auto base_path = games_dir / (game_id + ".json");
  const auto local_path = games_dir / (game_id + ".local.json");
  auto base_text = fs.read(base_path);
  if (!base_text) return std::unexpected(make_error(ExitCode::manifest_invalid, "cannot read " + game_id + ".json"));
  json::ParseOptions po;
  auto base = json::parse(*base_text, po);
  if (!base) return std::unexpected(make_error(ExitCode::manifest_invalid, game_id + ".json: " + json::to_string(base.error())));
  Value combined = overlay.clone();
  if (fs.exists(local_path)) {
    auto lt = fs.read(local_path);
    if (!lt) return std::unexpected(make_error(ExitCode::failure, "cannot read the existing overlay"));
    auto existing = json::parse(*lt, po);
    if (!existing) return std::unexpected(make_error(ExitCode::manifest_invalid, "existing overlay: " + json::to_string(existing.error())));
    combined = combine_overlays(*existing, overlay);
  }
  auto merged = merge_overlay(*base, combined);
  if (!merged) return std::unexpected(merged.error());
  if (auto m = parse_manifest(merged->dump(0), game_id); !m) return std::unexpected(m.error());
  if (auto w = fs.write_atomic(local_path, dump_canonical(combined)); !w)
    return std::unexpected(make_error(ExitCode::failure, "cannot write the overlay: " + w.error()));
  return {};
}

}  // namespace vi::tune
