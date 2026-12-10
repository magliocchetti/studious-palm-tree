// Settings write plans + journaled transaction (see vi/tune/settings_txn.h).
#include "vi/tune/settings_txn.h"

#include <algorithm>
#include <cwctype>
#include <sstream>

#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/log.h"
#include "vi/core/sha256.h"
#include "vi/core/win.h"
#include "vi/tune/json_pointer.h"
#include "vi/tune/xml_editor.h"

namespace vi::tune {

using json::Value;

namespace {

std::string file_name_of(const std::filesystem::path& p) { return vi::to_utf8(p.filename().wstring()); }

std::wstring lower(std::wstring s) {
  for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
  return s;
}

std::wstring strip_exe(std::wstring s) {
  s = lower(std::move(s));
  if (s.size() > 4 && s.ends_with(L".exe")) s.resize(s.size() - 4);
  return s;
}

// XML attribute text for a knob value: strings verbatim, numbers / booleans as their JSON text.
std::string xml_text(const Value& v) {
  if (const std::string* s = v.as_string()) return *s;
  json::DumpOptions o;
  o.indent = 0;
  o.round_trip_doubles = true;
  // Integers print without a fraction; round-trip doubles keep a ".0" only when they are whole numbers.
  return v.dump(o);
}

// The knob's value read back from XML text, typed like the knob (numbers parse when the knob is numeric).
Value typed_from_xml(const Knob& k, const std::string& text) {
  if (k.type != KnobType::Enum) {
    json::ParseOptions po;
    if (auto v = json::parse(text, po); v && v->is_number()) return std::move(*v);
    return Value(text);
  }
  for (const Value& e : k.values) {
    if (const std::string* s = e.as_string(); s && *s == text) return e.clone();
    if (!e.is_string() && xml_text(e) == text) return e.clone();
  }
  return Value(text);
}

std::expected<Value, std::string> read_knob_value(const Knob& k, const SettingsFile& f, const std::string& bytes) {
  if (f.format == SettingsFormat::JsonPointer) return jptr::read_value(bytes, k.locator);
  if (f.format == SettingsFormat::XmlValueAttr) {
    auto doc = xml::Document::parse(bytes);
    if (!doc) return std::unexpected(doc.error());
    auto loc = xml::parse_locator(k.locator);
    if (!loc) return std::unexpected(loc.error());
    auto v = doc->get(*loc);
    if (!v) return std::unexpected(v.error());
    return typed_from_xml(k, *v);
  }
  return std::unexpected("binary settings files have no readable knobs");
}

std::vector<std::string> split_lines(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == '\n') {
      out.push_back(std::move(cur));
      cur.clear();
    } else if (c != '\r') {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) out.push_back(std::move(cur));
  return out;
}

}  // namespace

size_t WritePlan::writes() const {
  return static_cast<size_t>(std::count_if(files.begin(), files.end(), [](const FileWrite& f) { return f.write; }));
}

json::Value WritePlan::to_json() const {
  Value root = Value::object();
  root["game"] = game_id;
  Value files_v = Value::array();
  for (const FileWrite& f : files) {
    Value e = Value::object();
    e["role"] = f.role;
    e["file_name"] = file_name_of(f.path);
    e["format"] = to_string(f.format);
    e["existed"] = f.existed;
    e["write"] = f.write;
    e["before_sha256"] = f.before_sha256;
    e["after_sha256"] = f.after_sha256;
    e["on_onedrive"] = f.on_onedrive;
    Value ch = Value::array();
    for (const KnobChange& c : f.changes) {
      Value cv = Value::object();
      cv["knob"] = c.knob;
      cv["locator"] = c.locator;
      cv["old"] = c.old_value.clone();
      cv["new"] = c.new_value.clone();
      ch.push(std::move(cv));
    }
    e["changes"] = std::move(ch);
    files_v.push(std::move(e));
  }
  root["files"] = std::move(files_v);
  Value w = Value::array();
  for (const std::string& s : warnings) w.push(s);
  root["warnings"] = std::move(w);
  return root;
}

std::string WritePlan::describe() const {
  std::ostringstream os;
  os << "settings plan for " << game_id << ": " << writes() << " file(s) written, " << (files.size() - writes())
     << " snapshot(s)\n";
  for (const std::string& w : warnings) os << "  WARNING: " << w << "\n";
  for (const FileWrite& f : files) {
    os << "  [" << f.role << "] " << file_name_of(f.path) << " (" << to_string(f.format) << ", "
       << (f.write ? "write" : "snapshot only") << ")\n";
    if (!f.write) continue;
    json::DumpOptions one_line;
    one_line.indent = 0;
    one_line.round_trip_doubles = true;
    for (const KnobChange& c : f.changes)
      os << "    " << c.knob << " (" << c.locator << "): " << c.old_value.dump(one_line) << " -> "
         << c.new_value.dump(one_line) << "\n";
    if (f.format != SettingsFormat::Binary) {
      const auto a = split_lines(f.before);
      const auto b = split_lines(f.after);
      if (a.size() == b.size()) {
        for (size_t i = 0; i < a.size(); ++i)
          if (a[i] != b[i]) os << "    @@ line " << (i + 1) << "\n    -" << a[i] << "\n    +" << b[i] << "\n";
      } else {
        os << "    (line count " << a.size() << " -> " << b.size() << ")\n";
        for (const std::string& l : a) os << "    -" << l << "\n";
        for (const std::string& l : b) os << "    +" << l << "\n";
      }
    }
    os << "    sha256 " << f.before_sha256 << " -> " << f.after_sha256 << "\n";
  }
  return os.str();
}

std::vector<KnobReading> read_knobs(const GameManifest& m, IFileSystem& fs, const PathContext& ctx) {
  std::vector<KnobReading> out;
  for (const Knob& k : m.knobs) {
    KnobReading r;
    r.knob = k.name;
    const SettingsFile* f = m.find_file(k.file);
    std::expected<std::filesystem::path, std::string> path = std::unexpected(std::string("no such settings file"));
    if (f && f->provenance == Provenance::Unverified)  // same rule as plan_settings: an unconfirmed path is never read
      path = std::unexpected("settings file '" + f->role + "' has an unverified path: not read until learn mode confirms it");
    else if (f)
      path = expand_path(f->path, ctx);
    if (!path) {
      r.error = path.error();
    } else if (auto bytes = fs.read(*path); !bytes) {
      r.error = "cannot read " + file_name_of(*path) + ": " + bytes.error();
    } else if (auto v = read_knob_value(k, *f, *bytes); !v) {
      r.error = v.error();
    } else {
      r.value = std::move(*v);
    }
    out.push_back(std::move(r));
  }
  return out;
}

std::expected<WritePlan, TuneError> plan_settings(const GameManifest& m, const SettingsDelta& delta, IFileSystem& fs,
                                                  const PathContext& ctx) {
  if (auto v = validate_delta(m, delta); !v) return std::unexpected(v.error());
  // Every requested knob must land in a writable file. The loop below skips unverified files entirely, so without this
  // check a writable knob declared in an unverified (or documented) file would be silently dropped from the plan and a
  // sweep would measure identical configurations under different names.
  for (const auto& [name, value] : delta) {
    const Knob* k = m.find_knob(name);
    const SettingsFile* f = k ? m.find_file(k->file) : nullptr;
    if (!f)
      return std::unexpected(make_error(ExitCode::manifest_invalid,
                                        "knob '" + name + "': its settings file is not declared"));
    if (!writable(f->provenance))
      return std::unexpected(make_error(ExitCode::usage, "knob '" + name + "' lives in settings file '" + f->role +
                                                             "' with provenance " + to_string(f->provenance) +
                                                             ": that file is never written (learn mode confirms it)"));
  }
  WritePlan plan;
  plan.game_id = m.id;
  for (const SettingsFile& f : m.settings_files) {
    if (f.provenance == Provenance::Unverified) continue;  // an unconfirmed path is never read nor written
    auto path = expand_path(f.path, ctx);
    if (!path) return std::unexpected(make_error(ExitCode::manifest_invalid, "settings file '" + f.role + "': " + path.error()));
    FileWrite fw;
    fw.role = f.role;
    fw.path = *path;
    fw.format = f.format;
    fw.existed = fs.exists(*path);
    if (fw.existed) {
      auto bytes = fs.read(*path);
      if (!bytes)
        return std::unexpected(make_error(ExitCode::failure, "cannot read settings file '" + f.role + "': " + bytes.error()));
      fw.before = std::move(*bytes);
      fw.before_sha256 = vi::sha256_hex(fw.before);
    }
    fw.on_onedrive = fs.is_under_onedrive(*path);
    if (fw.on_onedrive)
      plan.warnings.push_back("settings file '" + f.role + "' is under OneDrive: sync may race the write (verified after "
                              "the write and after the run)");
    std::vector<std::pair<const Knob*, const Value*>> edits;
    for (const auto& [name, value] : delta) {
      const Knob* k = m.find_knob(name);
      if (k->file == f.role) edits.emplace_back(k, &value);
    }
    if (!edits.empty()) {
      if (!writable(f.provenance))
        return std::unexpected(make_error(ExitCode::usage, "settings file '" + f.role + "' has provenance " +
                                                               to_string(f.provenance) + ": it is never written"));
      if (f.format == SettingsFormat::Binary)
        return std::unexpected(make_error(ExitCode::usage, "settings file '" + f.role + "' is binary: snapshot only"));
      std::string cur = fw.existed ? fw.before : std::string();
      if (f.format == SettingsFormat::JsonPointer) {
        if (!fw.existed) cur = "{}";
        std::vector<jptr::Edit> je;
        for (const auto& [k, v] : edits) {
          KnobChange c;
          c.knob = k->name;
          c.locator = k->locator;
          if (auto old = jptr::read_value(cur, k->locator)) c.old_value = std::move(*old);
          c.new_value = v->clone();
          fw.changes.push_back(std::move(c));
          je.push_back({k->locator, v->clone()});
        }
        auto edited = jptr::edit_text(cur, je);
        if (!edited)
          return std::unexpected(make_error(ExitCode::failure, "settings file '" + f.role + "': " + edited.error()));
        fw.after = std::move(*edited);
      } else {
        if (!fw.existed)
          return std::unexpected(make_error(ExitCode::failure, "settings file '" + f.role +
                                                                   "' does not exist: an XML file is never created"));
        auto doc = xml::Document::parse(cur);
        if (!doc) return std::unexpected(make_error(ExitCode::failure, "settings file '" + f.role + "': " + doc.error()));
        for (const auto& [k, v] : edits) {
          auto loc = xml::parse_locator(k->locator);
          if (!loc) return std::unexpected(make_error(ExitCode::manifest_invalid, loc.error()));
          KnobChange c;
          c.knob = k->name;
          c.locator = k->locator;
          if (auto old = doc->get(*loc)) c.old_value = typed_from_xml(*k, *old);
          c.new_value = v->clone();
          if (auto s = doc->set(*loc, xml_text(*v)); !s)
            return std::unexpected(make_error(ExitCode::failure, "settings file '" + f.role + "': " + s.error()));
          fw.changes.push_back(std::move(c));
        }
        fw.after = doc->bytes();
      }
      fw.after_sha256 = vi::sha256_hex(fw.after);
      fw.write = fw.after_sha256 != fw.before_sha256 || !fw.existed;
    }
    if (!fw.write) {
      // A snapshot of a file that does not exist protects nothing, and "restoring" it would delete a file the game
      // creates on its first launch: such files are left out of the transaction.
      if (!fw.existed) continue;
      fw.after = fw.before;
      fw.after_sha256 = fw.before_sha256;
    }
    plan.files.push_back(std::move(fw));
  }
  return plan;
}

std::vector<ProcessEntry> matching_processes(const GameManifest& m, const std::vector<ProcessEntry>& snapshot) {
  std::vector<std::wstring> names;
  for (const std::string& n : m.process_match.image_names) names.push_back(strip_exe(vi::to_wide(n)));
  for (const std::string& n : m.launcher_images) names.push_back(strip_exe(vi::to_wide(n)));
  std::vector<ProcessEntry> out;
  for (const ProcessEntry& p : snapshot) {
    const std::wstring img = strip_exe(p.image_name);
    if (std::find(names.begin(), names.end(), img) != names.end()) out.push_back(p);
  }
  return out;
}

// ---- transaction ------------------------------------------------------------------------------------------------

std::filesystem::path default_backup_dir() { return vi::fs::data_dir() / "tune" / "backups"; }

SettingsTxn::SettingsTxn(UndoJournal& journal, std::shared_ptr<IFileSystem> fs, std::filesystem::path backup_dir,
                         TxnHooks hooks)
    : journal_(journal), fs_(std::move(fs)), backup_dir_(std::move(backup_dir)), hooks_(std::move(hooks)) {}

SettingsTxn::~SettingsTxn() {
  if (applied()) {
    if (auto r = restore(); !r) VI_ERROR("settings restore in destructor failed: %s", r.error().message.c_str());
  }
}

std::expected<void, TuneError> SettingsTxn::apply(const WritePlan& plan, const std::vector<ProcessEntry>& running) {
  if (applied()) return std::unexpected(make_error(ExitCode::failure, "settings transaction already applied"));
  if (!running.empty()) {
    std::string names;
    for (const ProcessEntry& p : running) names += (names.empty() ? "" : ", ") + vi::to_utf8(p.image_name);
    return std::unexpected(make_error(ExitCode::game_running,
                                      "the game or its launcher is running (" + names + "): settings are locked"));
  }
  plan_ = plan;
  if (auto d = fs_->create_directories(backup_dir_); !d)
    return std::unexpected(make_error(ExitCode::failure, "cannot create the backup directory: " + d.error()));
  auto stage = [&](std::string_view s, const FileWrite& f) {
    if (hooks_.on_stage) hooks_.on_stage(s, f);
  };
  for (size_t i = 0; i < plan_.files.size(); ++i) {
    const FileWrite& f = plan_.files[i];
    // 1. The file must still be what the plan saw.
    const bool exists_now = fs_->exists(f.path);
    std::string now_sha;
    if (exists_now) {
      auto bytes = fs_->read(f.path);
      if (!bytes) {
        (void)restore();
        return std::unexpected(make_error(ExitCode::failure, "cannot read settings file '" + f.role + "': " + bytes.error()));
      }
      now_sha = vi::sha256_hex(*bytes);
    }
    if (exists_now != f.existed || now_sha != f.before_sha256) {
      (void)restore();
      return std::unexpected(make_error(ExitCode::game_running,
                                        "settings file '" + f.role + "' changed since the plan was made: re-plan"));
    }
    // 2. Journal first.
    Value before = Value::object();
    before["existed"] = f.existed;
    before["sha256"] = f.before_sha256;
    before["size"] = static_cast<uint64_t>(f.before.size());
    const std::filesystem::path backup = backup_dir_ / (f.before_sha256.empty() ? std::string("absent") : f.before_sha256 + ".bak");
    before["backup"] = f.existed ? vi::to_utf8(backup.generic_wstring()) : std::string();
    Value after = Value::object();
    after["sha256"] = f.after_sha256;
    after["write"] = f.write;
    after["role"] = f.role;
    after["game"] = plan_.game_id;
    auto id = journal_.record(kJournalKindSettingsFile, vi::to_utf8(f.path.generic_wstring()), before, after);
    if (!id) {
      (void)restore();
      return std::unexpected(make_error(ExitCode::failure, "undo journal record failed (nothing written): " + id.error()));
    }
    entries_.push_back({i, *id});
    stage("recorded", f);
    // 3. Backup (content-addressed; an identical earlier backup is reused).
    if (f.existed) {
      bool have = false;
      if (fs_->exists(backup))
        if (auto b = fs_->read(backup); b && vi::sha256_hex(*b) == f.before_sha256) have = true;
      if (!have) {
        if (auto w = fs_->write_atomic(backup, f.before); !w) {
          (void)restore();
          return std::unexpected(make_error(ExitCode::failure, "cannot write the backup of '" + f.role + "': " + w.error()));
        }
      }
    }
    stage("backed_up", f);
    if (!f.write) continue;
    // 4. Write.
    if (auto w = fs_->write_atomic(f.path, f.after); !w) {
      (void)restore();
      return std::unexpected(make_error(ExitCode::failure, "cannot write settings file '" + f.role + "': " + w.error()));
    }
    stage("written", f);
    // 5. Verify.
    auto re = fs_->read(f.path);
    if (!re || vi::sha256_hex(*re) != f.after_sha256) {
      (void)restore();
      return std::unexpected(make_error(ExitCode::failure, "settings file '" + f.role + "' did not verify after the write"));
    }
  }
  return {};
}

std::vector<DriftEntry> SettingsTxn::check_drift() const {
  std::vector<DriftEntry> out;
  for (const Applied& a : entries_) {
    const FileWrite& f = plan_.files[a.file_index];
    if (!f.write) continue;
    DriftEntry d;
    d.role = f.role;
    d.file_name = file_name_of(f.path);
    d.expected_sha256 = f.after_sha256;
    if (auto bytes = fs_->read(f.path); !bytes) {
      d.error = bytes.error();
    } else {
      d.actual_sha256 = vi::sha256_hex(*bytes);
      if (d.actual_sha256 == d.expected_sha256) continue;
    }
    out.push_back(std::move(d));
  }
  return out;
}

std::expected<void, TuneError> SettingsTxn::restore() {
  std::string errors;
  while (!entries_.empty()) {
    const Applied a = entries_.back();
    const auto pend = journal_.pending();
    const auto it = std::find_if(pend.begin(), pend.end(), [&](const JournalEntry& e) { return e.id == a.journal_id; });
    if (it != pend.end()) {
      if (auto r = restore_settings_file_entry(*it, *fs_); !r) {
        errors += (errors.empty() ? "" : "; ") + r.error();
        entries_.pop_back();
        continue;  // stays pending in the journal: `vi_tune recover` retries it
      }
      if (auto mr = journal_.mark_restored(a.journal_id); !mr) errors += (errors.empty() ? "" : "; ") + mr.error();
    }
    entries_.pop_back();
  }
  if (!errors.empty()) return std::unexpected(make_error(ExitCode::failure, "settings restore: " + errors));
  return {};
}

std::expected<void, std::string> restore_settings_file_entry(const JournalEntry& entry, IFileSystem& fs) {
  const std::filesystem::path path(vi::to_wide(entry.key));
  const std::string name = file_name_of(path);
  const Value* existed_v = entry.before.find("existed");
  const Value* sha_v = entry.before.find("sha256");
  const Value* backup_v = entry.before.find("backup");
  if (!existed_v || !existed_v->as_bool() || !sha_v || !sha_v->as_string() || !backup_v || !backup_v->as_string())
    return std::unexpected("settings_file entry for " + name + " is malformed");
  const bool existed = *existed_v->as_bool();
  const std::string& sha = *sha_v->as_string();
  const bool now = fs.exists(path);
  if (!existed) {
    if (!now) return {};
    if (auto r = fs.remove(path); !r) return std::unexpected("cannot remove " + name + ": " + r.error());
    return {};
  }
  if (now) {
    if (auto cur = fs.read(path); cur && vi::sha256_hex(*cur) == sha) return {};  // never written / already back
  }
  const std::filesystem::path backup(vi::to_wide(*backup_v->as_string()));
  auto b = fs.read(backup);
  if (!b) return std::unexpected("backup of " + name + " is unreadable: " + b.error());
  if (vi::sha256_hex(*b) != sha) return std::unexpected("backup of " + name + " does not match the journaled sha256");
  if (auto w = fs.write_atomic(path, *b); !w) return std::unexpected("cannot restore " + name + ": " + w.error());
  auto re = fs.read(path);
  if (!re || vi::sha256_hex(*re) != sha) return std::unexpected(name + " did not verify after the restore");
  return {};
}

void register_settings_file_restorer(UndoJournal& journal, std::shared_ptr<IFileSystem> fs) {
  journal.register_restorer(std::string(kJournalKindSettingsFile),
                            [fs](const JournalEntry& e) -> std::expected<void, std::string> {
                              return restore_settings_file_entry(e, *fs);
                            });
}

}  // namespace vi::tune
