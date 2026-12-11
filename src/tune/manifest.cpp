// Game manifest loader / validator (see vi/tune/manifest.h).
#include "vi/tune/manifest.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/win.h"
#include "vi/tune/json_pointer.h"
#include "vi/tune/xml_editor.h"

namespace vi::tune {

using json::Value;

const char* to_string(ExitCode c) {
  switch (c) {
    case ExitCode::ok: return "ok";
    case ExitCode::failure: return "failure";
    case ExitCode::usage: return "usage";
    case ExitCode::game_running: return "game_running";
    case ExitCode::manifest_invalid: return "manifest_invalid";
    case ExitCode::capture_unavailable: return "capture_unavailable";
    case ExitCode::pending_journal: return "pending_journal";
    case ExitCode::elevated_launch: return "elevated_launch";
    case ExitCode::all_runs_invalid: return "all_runs_invalid";
  }
  return "?";
}

std::string to_string(const TuneError& e) { return std::string(to_string(e.exit)) + ": " + e.message; }

const char* to_string(Provenance p) {
  switch (p) {
    case Provenance::InTree: return "in-tree";
    case Provenance::Documented: return "documented";
    case Provenance::ObservedOnThisMachine: return "observed-on-this-machine";
    case Provenance::Unverified: return "unverified";
  }
  return "?";
}

std::optional<Provenance> provenance_from_string(std::string_view s) {
  if (s == "in-tree") return Provenance::InTree;
  if (s == "documented") return Provenance::Documented;
  if (s == "observed-on-this-machine") return Provenance::ObservedOnThisMachine;
  if (s == "unverified") return Provenance::Unverified;
  return std::nullopt;
}

const char* to_string(SettingsFormat f) {
  switch (f) {
    case SettingsFormat::JsonPointer: return "json_pointer";
    case SettingsFormat::XmlValueAttr: return "xml_value_attr";
    case SettingsFormat::Binary: return "binary";
  }
  return "?";
}

std::optional<SettingsFormat> settings_format_from_string(std::string_view s) {
  if (s == "json_pointer") return SettingsFormat::JsonPointer;
  if (s == "xml_value_attr") return SettingsFormat::XmlValueAttr;
  if (s == "binary") return SettingsFormat::Binary;
  return std::nullopt;
}

const char* to_string(LaunchKind k) {
  switch (k) {
    case LaunchKind::Direct: return "direct";
    case LaunchKind::Uri: return "uri";
    case LaunchKind::Manual: return "manual";
    case LaunchKind::ForbiddenForSweeps: return "forbidden_for_sweeps";
  }
  return "?";
}

const char* to_string(BenchmarkKind k) {
  switch (k) {
    case BenchmarkKind::Cli: return "cli";
    case BenchmarkKind::MenuOnly: return "menu_only";
    case BenchmarkKind::None: return "none";
  }
  return "?";
}

const char* to_string(KnobType t) {
  switch (t) {
    case KnobType::Number: return "number";
    case KnobType::Integer: return "integer";
    case KnobType::Enum: return "enum";
  }
  return "?";
}

const char* to_string(CaptureMode m) {
  switch (m) {
    case CaptureMode::Etw: return "etw";
    case CaptureMode::Inproc: return "inproc";
    case CaptureMode::None: return "none";
  }
  return "?";
}

std::optional<CaptureMode> capture_mode_from_string(std::string_view s) {
  if (s == "etw") return CaptureMode::Etw;
  if (s == "inproc") return CaptureMode::Inproc;
  if (s == "none") return CaptureMode::None;
  return std::nullopt;
}

const Knob* GameManifest::find_knob(std::string_view name) const {
  for (const Knob& k : knobs)
    if (k.name == name) return &k;
  return nullptr;
}
const SettingsFile* GameManifest::find_file(std::string_view role) const {
  for (const SettingsFile& f : settings_files)
    if (f.role == role) return &f;
  return nullptr;
}
const LaunchMode* GameManifest::find_launch_mode(std::string_view name) const {
  for (const LaunchMode& l : launch_modes)
    if (l.name == name) return &l;
  return nullptr;
}
const LaunchMode* GameManifest::default_launch_mode() const {
  for (const LaunchMode& l : launch_modes)
    if (l.is_default) return &l;
  return nullptr;
}
size_t GameManifest::writable_knob_count() const {
  return static_cast<size_t>(std::count_if(knobs.begin(), knobs.end(), [](const Knob& k) { return writable(k.provenance); }));
}

namespace {

struct ManifestError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(const std::string& msg) { throw ManifestError(msg); }

// Strict object reader: every key must be consumed, otherwise finish() reports it as unknown.
class Obj {
 public:
  Obj(const Value& v, std::string ctx) : ctx_(std::move(ctx)) {
    o_ = v.as_object();
    if (!o_) fail(ctx_ + ": must be an object");
  }
  const Value* get(std::string_view key) {
    for (const auto& [k, v] : *o_) {
      if (k == key) {
        used_.insert(k);
        return &v;
      }
    }
    return nullptr;
  }
  const Value& req(std::string_view key) {
    const Value* v = get(key);
    if (!v) fail(ctx_ + ": missing required key '" + std::string(key) + "'");
    return *v;
  }
  std::string str(std::string_view key, bool required, std::string def = {}) {
    const Value* v = required ? &req(key) : get(key);
    if (!v) return def;
    const std::string* s = v->as_string();
    if (!s) fail(ctx_ + "." + std::string(key) + ": must be a string");
    return *s;
  }
  bool boolean(std::string_view key, bool required, bool def = false) {
    const Value* v = required ? &req(key) : get(key);
    if (!v) return def;
    const auto b = v->as_bool();
    if (!b) fail(ctx_ + "." + std::string(key) + ": must be true or false");
    return *b;
  }
  double number(std::string_view key, bool required, double def = 0) {
    const Value* v = required ? &req(key) : get(key);
    if (!v) return def;
    const auto d = v->is_number() ? v->as_double() : std::nullopt;
    if (!d || !std::isfinite(*d)) fail(ctx_ + "." + std::string(key) + ": must be a finite number");
    return *d;
  }
  std::vector<std::string> strings(std::string_view key, bool required) {
    const Value* v = required ? &req(key) : get(key);
    std::vector<std::string> out;
    if (!v) return out;
    const json::Array* a = v->as_array();
    if (!a) fail(ctx_ + "." + std::string(key) + ": must be an array of strings");
    for (const Value& e : *a) {
      const std::string* s = e.as_string();
      if (!s) fail(ctx_ + "." + std::string(key) + ": must be an array of strings");
      out.push_back(*s);
    }
    return out;
  }
  const json::Object& object() const { return *o_; }
  void finish() const {
    for (const auto& [k, v] : *o_)
      if (!used_.contains(k)) fail(ctx_ + ": unknown key '" + k + "'");
  }
  const std::string& ctx() const { return ctx_; }

 private:
  const json::Object* o_ = nullptr;
  std::string ctx_;
  std::set<std::string, std::less<>> used_;
};

Provenance read_provenance(Obj& o, bool required, Provenance def) {
  const Value* v = required ? &o.req("provenance") : o.get("provenance");
  if (!v) return def;
  const std::string* s = v->as_string();
  if (!s) fail(o.ctx() + ".provenance: must be a string");
  const auto p = provenance_from_string(*s);
  if (!p)
    fail(o.ctx() + ".provenance: '" + *s + "' is not one of in-tree, documented, observed-on-this-machine, unverified");
  return *p;
}

void require_source(const std::string& ctx, Provenance p, const std::string& source) {
  if (p == Provenance::Documented && source.empty())
    fail(ctx + ": provenance 'documented' needs a non-empty 'source' (the citation)");
}

procctl::Tier read_tier(const std::string& ctx, const std::string& s) {
  if (s == "T0") return procctl::Tier::T0_NoHandle;
  if (s == "T1") return procctl::Tier::T1_QueryLimited;
  if (s == "T2") return procctl::Tier::T2_SetLimited;
  if (s == "T3") return procctl::Tier::T3_SetInformation;
  fail(ctx + ": max_tier '" + s + "' is out of range (T0..T3)");
}

const char* tier_name(procctl::Tier t) {
  switch (t) {
    case procctl::Tier::T0_NoHandle: return "T0";
    case procctl::Tier::T1_QueryLimited: return "T1";
    case procctl::Tier::T2_SetLimited: return "T2";
    case procctl::Tier::T3_SetInformation: return "T3";
  }
  return "?";
}

bool valid_id(std::string_view id) {
  if (id.empty() || id.size() > 64) return false;
  for (char c : id)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
  return true;
}

Knob read_knob(const std::string& name, const Value& v) {
  Obj o(v, "knobs." + name);
  Knob k;
  k.name = name;
  k.file = o.str("file", true);
  k.locator = o.str("locator", true);
  const std::string type = o.str("type", false);
  const Value* values = o.get("values");
  const Value* range = o.get("range");
  if (values && range) fail(o.ctx() + ": give either 'values' or 'range', not both");
  if (!values && !range) fail(o.ctx() + ": needs 'values' or 'range'");
  if (values) {
    const json::Array* a = values->as_array();
    if (!a || a->empty()) fail(o.ctx() + ".values: must be a non-empty array");
    for (const Value& e : *a) {
      if (!e.is_string() && !e.is_number() && !e.is_bool()) fail(o.ctx() + ".values: entries must be scalars");
      k.values.push_back(e.clone());
    }
    k.type = KnobType::Enum;
    if (!type.empty() && type != "enum") fail(o.ctx() + ": 'values' requires type 'enum'");
  } else {
    const json::Array* a = range->as_array();
    if (!a || a->size() != 2) fail(o.ctx() + ".range: must be [min, max]");
    const auto lo = (*a)[0].is_number() ? (*a)[0].as_double() : std::nullopt;
    const auto hi = (*a)[1].is_number() ? (*a)[1].as_double() : std::nullopt;
    if (!lo || !hi || !std::isfinite(*lo) || !std::isfinite(*hi) || *lo > *hi)
      fail(o.ctx() + ".range: must be two finite numbers with min <= max");
    k.range = std::make_pair(*lo, *hi);
    if (type.empty() || type == "number") k.type = KnobType::Number;
    else if (type == "integer") k.type = KnobType::Integer;
    else fail(o.ctx() + ".type: a range needs type 'number' or 'integer'");
  }
  if (const Value* d = o.get("default")) k.default_value = d->clone();
  k.provenance = read_provenance(o, true, Provenance::Unverified);
  k.source = o.str("source", false);
  k.description = o.str("description", false);
  require_source(o.ctx(), k.provenance, k.source);
  o.finish();
  return k;
}

GameManifest read_manifest(const Value& root) {
  Obj o(root, "manifest");
  GameManifest m;
  const Value& schema = o.req("schema");
  const auto sv = schema.as_int64();
  if (!sv || *sv != kManifestSchema) fail("manifest.schema: must be 1");
  m.schema = kManifestSchema;
  m.id = o.str("id", true);
  if (!valid_id(m.id)) fail("manifest.id: must match [a-z0-9_]{1,64}");
  m.display_name = o.str("display_name", true);
  m.d3d_api = o.str("d3d_api", false);
  if (!m.d3d_api.empty() && m.d3d_api != "d3d12" && m.d3d_api != "d3d11")
    fail("manifest.d3d_api: must be d3d12, d3d11 or empty");
  m.notes = o.strings("notes", false);
  m.learnable = o.strings("learnable", false);

  if (const Value* stores = o.get("stores")) {
    Obj so(*stores, "stores");
    for (const auto& [name, v] : so.object()) {
      so.get(name);
      Obj e(v, "stores." + name);
      StoreEntry s;
      s.store = name;
      s.app_id = e.str("app_id", true);
      s.provenance = read_provenance(e, true, Provenance::Unverified);
      s.source = e.str("source", false);
      require_source(e.ctx(), s.provenance, s.source);
      e.finish();
      m.stores.push_back(std::move(s));
    }
    so.finish();
  }
  if (const Value* disc = o.get("install_discovery")) {
    const json::Array* a = disc->as_array();
    if (!a) fail("install_discovery: must be an array");
    for (size_t i = 0; i < a->size(); ++i) {
      Obj e((*a)[i], "install_discovery[" + std::to_string(i) + "]");
      InstallRule r;
      r.kind = e.str("kind", true);
      if (r.kind != "bin_dir" && r.kind != "path" && r.kind != "steam_app")
        fail(e.ctx() + ".kind: must be bin_dir, path or steam_app");
      r.value = e.str("value", true);
      r.provenance = read_provenance(e, true, Provenance::Unverified);
      r.source = e.str("source", false);
      require_source(e.ctx(), r.provenance, r.source);
      e.finish();
      m.install_discovery.push_back(std::move(r));
    }
  }
  {
    Obj p(o.req("process_match"), "process_match");
    m.process_match.image_names = p.strings("image_names", true);
    m.process_match.provenance = read_provenance(p, true, Provenance::Unverified);
    m.process_match.source = p.str("source", false);
    m.process_match.fallback = p.str("fallback", false, "none");
    if (m.process_match.fallback != "none" && m.process_match.fallback != "launched_process")
      fail("process_match.fallback: must be none or launched_process");
    require_source(p.ctx(), m.process_match.provenance, m.process_match.source);
    p.finish();
  }
  m.launcher_images = o.strings("launcher_images", false);
  {
    Obj a(o.req("anti_cheat"), "anti_cheat");
    m.anti_cheat.vendor = a.str("vendor", true);
    m.anti_cheat.kernel = a.boolean("kernel", true);
    m.anti_cheat.forbidden_in_game_dir = a.strings("forbidden_in_game_dir", false);
    m.anti_cheat.max_tier = read_tier(a.ctx(), a.str("max_tier", true));
    m.anti_cheat.provenance = read_provenance(a, true, Provenance::InTree);
    m.anti_cheat.source = a.str("source", false);
    require_source(a.ctx(), m.anti_cheat.provenance, m.anti_cheat.source);
    a.finish();
  }
  if (const Value* files = o.get("settings_files")) {
    const json::Array* a = files->as_array();
    if (!a) fail("settings_files: must be an array");
    for (size_t i = 0; i < a->size(); ++i) {
      Obj e((*a)[i], "settings_files[" + std::to_string(i) + "]");
      SettingsFile f;
      f.role = e.str("role", true);
      const std::string fmt = e.str("format", true);
      const auto sf = settings_format_from_string(fmt);
      if (!sf) fail(e.ctx() + ".format: '" + fmt + "' is not json_pointer, xml_value_attr or binary");
      f.format = *sf;
      f.path = e.str("path", true);
      f.provenance = read_provenance(e, true, Provenance::Unverified);
      f.source = e.str("source", false);
      require_source(e.ctx(), f.provenance, f.source);
      e.finish();
      m.settings_files.push_back(std::move(f));
    }
  }
  if (const Value* knobs = o.get("knobs")) {
    Obj ko(*knobs, "knobs");
    for (const auto& [name, v] : ko.object()) {
      ko.get(name);
      m.knobs.push_back(read_knob(name, v));
    }
    ko.finish();
  }
  if (const Value* kf = o.get("knobs_from"); kf && !kf->is_null()) {
    Obj e(*kf, "knobs_from");
    KnobsFrom k;
    k.kind = e.str("kind", true);
    if (k.kind != "cli_schema") fail("knobs_from.kind: only 'cli_schema' is supported");
    k.args = e.strings("args", true);
    k.launch_mode = e.str("launch_mode", false);
    k.file = e.str("file", false);
    e.finish();
    m.knobs_from = std::move(k);
  }
  {
    Obj lm(o.req("launch_modes"), "launch_modes");
    for (const auto& [name, v] : lm.object()) {
      lm.get(name);
      Obj e(v, "launch_modes." + name);
      LaunchMode l;
      l.name = name;
      const std::string kind = e.str("kind", true);
      if (kind == "direct") l.kind = LaunchKind::Direct;
      else if (kind == "uri") l.kind = LaunchKind::Uri;
      else if (kind == "manual") l.kind = LaunchKind::Manual;
      else if (kind == "forbidden_for_sweeps") l.kind = LaunchKind::ForbiddenForSweeps;
      else fail(e.ctx() + ".kind: must be direct, uri, manual or forbidden_for_sweeps");
      l.is_default = e.boolean("default", false);
      l.exe = e.str("exe", false);
      l.args = e.strings("args", false);
      l.uri = e.str("uri", false);
      l.note = e.str("note", false);
      l.reason = e.str("reason", false);
      e.finish();
      m.launch_modes.push_back(std::move(l));
    }
    lm.finish();
  }
  {
    Obj b(o.req("benchmark"), "benchmark");
    const std::string kind = b.str("kind", true);
    if (kind == "cli") m.benchmark.kind = BenchmarkKind::Cli;
    else if (kind == "menu_only") m.benchmark.kind = BenchmarkKind::MenuOnly;
    else if (kind == "none") m.benchmark.kind = BenchmarkKind::None;
    else fail("benchmark.kind: must be cli, menu_only or none");
    m.benchmark.measure_unit = b.str("measure_unit", false, "seconds");
    if (m.benchmark.measure_unit != "frames" && m.benchmark.measure_unit != "seconds")
      fail("benchmark.measure_unit: must be frames or seconds");
    m.benchmark.window = b.str("window", false, "trailing_frames");
    if (m.benchmark.window != "trailing_frames" && m.benchmark.window != "app_frame_id")
      fail("benchmark.window: must be trailing_frames or app_frame_id");
    if (m.benchmark.window == "app_frame_id" && m.benchmark.measure_unit != "frames")
      fail("benchmark.window: app_frame_id needs measure_unit frames");
    if (const Value* nw = b.get("null_workload"); nw && !nw->is_null()) {
      if (!nw->is_object()) fail("benchmark.null_workload: must be an object (knob -> value) or null");
      m.benchmark.null_workload = nw->clone();
    }
    m.benchmark.result_parser = b.str("result_parser", false);
    m.benchmark.timeout_s = b.number("timeout_s", false, 900);
    m.benchmark.note = b.str("note", false);
    b.finish();
  }
  {
    Obj c(o.req("capture"), "capture");
    const std::string pref = c.str("preferred", true);
    const std::string fb = c.str("fallback", true);
    const auto p = capture_mode_from_string(pref);
    const auto f = capture_mode_from_string(fb);
    if (!p || *p == CaptureMode::None) fail("capture.preferred: must be etw or inproc");
    if (!f) fail("capture.fallback: must be etw, inproc or none");
    m.capture.preferred = *p;
    m.capture.fallback = *f;
    c.finish();
  }
  if (const Value* art = o.get("artifacts")) {
    Obj a(*art, "artifacts");
    for (const auto& [name, v] : a.object()) {
      a.get(name);
      const std::string* s = v.as_string();
      if (!s) fail("artifacts." + name + ": must be a path template string");
      m.artifacts.emplace_back(name, *s);
    }
    a.finish();
  }
  o.finish();
  return m;
}

}  // namespace

std::expected<void, TuneError> validate_manifest(const GameManifest& m) {
  auto bad = [](std::string msg) { return std::unexpected(make_error(ExitCode::manifest_invalid, std::move(msg))); };
  // Kernel anti-cheat: never a direct launch (the launcher would create the game process and hold its handle), and
  // never a write tier above T2 (PROCESS_SET_INFORMATION is strippable by ObRegisterCallbacks; procctl.h).
  if (m.anti_cheat.kernel) {
    if (static_cast<int>(m.anti_cheat.max_tier) > static_cast<int>(procctl::Tier::T2_SetLimited))
      return bad("anti_cheat: kernel anti-cheat allows at most max_tier T2 (got " +
                 std::string(tier_name(m.anti_cheat.max_tier)) + ")");
    for (const LaunchMode& l : m.launch_modes)
      if (l.kind == LaunchKind::Direct)
        return bad("launch_modes." + l.name + ": a direct launch is not allowed for a kernel anti-cheat title");
  }
  size_t defaults = 0;
  for (const LaunchMode& l : m.launch_modes) {
    if (l.is_default) ++defaults;
    if (l.is_default && l.kind == LaunchKind::ForbiddenForSweeps)
      return bad("launch_modes." + l.name + ": a forbidden_for_sweeps mode cannot be the default");
    if (l.kind == LaunchKind::Direct && l.exe.empty()) return bad("launch_modes." + l.name + ": direct needs 'exe'");
    if (l.kind == LaunchKind::Uri && l.uri.empty()) return bad("launch_modes." + l.name + ": uri needs 'uri'");
    if (l.kind != LaunchKind::Direct && (!l.exe.empty() || !l.args.empty()))
      return bad("launch_modes." + l.name + ": 'exe'/'args' are only valid for direct launches");
    if (l.kind != LaunchKind::Uri && !l.uri.empty()) return bad("launch_modes." + l.name + ": 'uri' only for uri launches");
  }
  if (!m.launch_modes.empty() && defaults != 1) return bad("launch_modes: exactly one mode must have default: true");
  if (m.capture.fallback == m.capture.preferred) return bad("capture: fallback must differ from preferred");

  std::set<std::string, std::less<>> roles;
  for (const SettingsFile& f : m.settings_files) {
    if (f.role.empty()) return bad("settings_files: empty role");
    if (!roles.insert(f.role).second) return bad("settings_files: duplicate role '" + f.role + "'");
  }
  for (const Knob& k : m.knobs) {
    const SettingsFile* f = m.find_file(k.file);
    if (!f) return bad("knobs." + k.name + ": file role '" + k.file + "' is not declared in settings_files");
    if (f->format == SettingsFormat::Binary)
      return bad("knobs." + k.name + ": binary settings files are snapshot / restore only (no knobs)");
    if (f->format == SettingsFormat::JsonPointer) {
      if (auto t = jptr::parse(k.locator); !t) return bad("knobs." + k.name + ".locator: " + t.error());
    } else if (auto l = xml::parse_locator(k.locator); !l) {
      return bad("knobs." + k.name + ".locator: " + l.error());
    }
    if (!k.default_value.is_null()) {
      if (auto c = check_knob_value(k, k.default_value); !c)
        return bad("knobs." + k.name + ".default: " + c.error());
    }
    if (k.type == KnobType::Integer && k.range &&
        (k.range->first != std::floor(k.range->first) || k.range->second != std::floor(k.range->second)))
      return bad("knobs." + k.name + ".range: integer knobs need integral bounds");
  }
  if (m.knobs_from) {
    if (!m.knobs_from->launch_mode.empty()) {
      const LaunchMode* l = m.find_launch_mode(m.knobs_from->launch_mode);
      if (!l || l->kind != LaunchKind::Direct) return bad("knobs_from.launch_mode: must name a direct launch mode");
    } else if (const LaunchMode* l = m.default_launch_mode(); !l || l->kind != LaunchKind::Direct) {
      return bad("knobs_from: needs a direct launch mode (the schema is printed by the title's own executable)");
    }
    if (!m.knobs_from->file.empty() && !m.find_file(m.knobs_from->file))
      return bad("knobs_from.file: role '" + m.knobs_from->file + "' is not declared");
  }
  if (!m.benchmark.null_workload.is_null()) {
    const json::Object* nw = m.benchmark.null_workload.as_object();
    if (!nw) return bad("benchmark.null_workload: must be an object (knob -> value)");
    for (const auto& [k, v] : *nw) {
      const Knob* kn = m.find_knob(k);
      // knobs_from may define it at run time: only check knobs declared statically.
      if (kn) {
        if (auto c = check_knob_value(*kn, v); !c) return bad("benchmark.null_workload." + k + ": " + c.error());
      } else if (!m.knobs_from) {
        return bad("benchmark.null_workload: unknown knob '" + k + "'");
      }
    }
  }
  static const std::set<std::string, std::less<>> kLearnable = {"stores",         "install_discovery", "process_match",
                                                                "launcher_images", "settings_files",   "knobs",
                                                                "benchmark"};
  for (const std::string& l : m.learnable)
    if (!kLearnable.contains(l)) return bad("learnable: '" + l + "' is not a learnable field");
  return {};
}

std::expected<GameManifest, TuneError> parse_manifest(std::string_view json_text, std::string_view expected_id) {
  json::ParseOptions po;
  po.reject_duplicate_keys = true;
  auto doc = json::parse(json_text, po);
  if (!doc) return std::unexpected(make_error(ExitCode::manifest_invalid, "manifest JSON: " + json::to_string(doc.error())));
  GameManifest m;
  try {
    m = read_manifest(*doc);
  } catch (const ManifestError& e) {
    return std::unexpected(make_error(ExitCode::manifest_invalid, e.what()));
  }
  if (!expected_id.empty() && m.id != expected_id)
    return std::unexpected(make_error(ExitCode::manifest_invalid,
                                      "manifest.id '" + m.id + "' does not match the file name '" + std::string(expected_id) + "'"));
  if (auto v = validate_manifest(m); !v) return std::unexpected(v.error());
  return m;
}

namespace {

Value merge_values(const Value& base, const Value& over) {
  if (base.is_object() && over.is_object()) {
    Value out = base.clone();
    json::Object* o = out.mutable_object();
    for (const auto& [k, v] : *over.as_object()) {
      bool found = false;
      for (auto& [bk, bv] : *o) {
        if (bk == k) {
          bv = merge_values(bv, v);
          found = true;
          break;
        }
      }
      if (!found) o->emplace_back(k, v.clone());
    }
    return out;
  }
  return over.clone();
}

std::optional<std::string> provenance_of(const Value& v) {
  if (const Value* p = v.find("provenance"))
    if (const std::string* s = p->as_string()) return *s;
  return std::nullopt;
}

}  // namespace

std::expected<Value, TuneError> merge_overlay(const Value& base, const Value& overlay) {
  auto bad = [](std::string msg) { return std::unexpected(make_error(ExitCode::manifest_invalid, "overlay: " + std::move(msg))); };
  const json::Object* bo = base.as_object();
  const json::Object* oo = overlay.as_object();
  if (!bo || !oo) return bad("base and overlay must be JSON objects");
  const Value* oschema = overlay.find("schema");
  if (!oschema || oschema->as_int64() != std::optional<int64_t>(kManifestSchema)) return bad("schema must be 1");
  const Value* oid = overlay.find("id");
  const Value* bid = base.find("id");
  if (!oid || !bid || !oid->as_string() || !bid->as_string() || *oid->as_string() != *bid->as_string())
    return bad("id must match the base manifest");
  std::set<std::string, std::less<>> learnable;
  if (const Value* l = base.find("learnable"); l && l->as_array())
    for (const Value& e : *l->as_array())
      if (const std::string* s = e.as_string()) learnable.insert(*s);
  const std::string observed = to_string(Provenance::ObservedOnThisMachine);
  const std::string in_tree = to_string(Provenance::InTree);
  for (const auto& [k, v] : *oo) {
    if (k == "schema" || k == "id") continue;
    if (!learnable.contains(k)) return bad("field '" + k + "' is not marked learnable in the base manifest");
    if (k == "knobs") {
      const json::Object* ko = v.as_object();
      if (!ko) return bad("knobs must be an object");
      const Value* bk = base.find("knobs");
      for (const auto& [name, kv] : *ko) {
        if (provenance_of(kv) != observed) return bad("knobs." + name + ": overlay knobs need provenance " + observed);
        if (bk)
          if (const Value* existing = bk->find(name); existing && provenance_of(*existing) == in_tree)
            return bad("knobs." + name + ": an overlay cannot replace an in-tree knob");
      }
    } else if (k == "settings_files") {
      const json::Array* a = v.as_array();
      if (!a) return bad("settings_files must be an array");
      for (const Value& f : *a)
        if (provenance_of(f) != observed) return bad("settings_files: overlay entries need provenance " + observed);
    } else if (k == "process_match") {
      if (provenance_of(v) != observed) return bad("process_match: overlay needs provenance " + observed);
    }
  }
  Value out = base.clone();
  json::Object* o = out.mutable_object();
  for (const auto& [k, v] : *oo) {
    if (k == "schema" || k == "id") continue;
    bool found = false;
    for (auto& [bk, bv] : *o) {
      if (bk == k) {
        // settings_files: entries are matched by role, so a learned file adds to / replaces one role only.
        if (k == "settings_files" && bv.is_array() && v.is_array()) {
          Value merged = bv.clone();
          for (const Value& f : *v.as_array()) {
            const Value* role = f.find("role");
            bool replaced = false;
            for (Value& e : *merged.mutable_array()) {
              const Value* er = e.find("role");
              if (role && er && *role == *er) {
                e = f.clone();
                replaced = true;
              }
            }
            if (!replaced) merged.push(f.clone());
          }
          bv = std::move(merged);
        } else {
          bv = merge_values(bv, v);
        }
        found = true;
        break;
      }
    }
    if (!found) o->emplace_back(k, v.clone());
  }
  return out;
}

std::expected<GameManifest, TuneError> load_manifest(IFileSystem& fs, const std::filesystem::path& games_dir,
                                                     std::string_view id) {
  if (!valid_id(id)) return std::unexpected(make_error(ExitCode::usage, "game id must match [a-z0-9_]{1,64}"));
  const std::filesystem::path base_path = games_dir / (std::string(id) + ".json");
  auto text = fs.read(base_path);
  if (!text)
    return std::unexpected(make_error(ExitCode::manifest_invalid, "cannot read manifest " + std::string(id) + ".json: " + text.error()));
  json::ParseOptions po;
  po.reject_duplicate_keys = true;
  auto base = json::parse(*text, po);
  if (!base)
    return std::unexpected(make_error(ExitCode::manifest_invalid, std::string(id) + ".json: " + json::to_string(base.error())));
  Value doc = std::move(*base);
  bool overlay = false;
  const std::filesystem::path local = games_dir / (std::string(id) + ".local.json");
  if (fs.exists(local)) {
    auto lt = fs.read(local);
    if (!lt) return std::unexpected(make_error(ExitCode::manifest_invalid, "cannot read " + std::string(id) + ".local.json: " + lt.error()));
    auto ov = json::parse(*lt, po);
    if (!ov)
      return std::unexpected(make_error(ExitCode::manifest_invalid, std::string(id) + ".local.json: " + json::to_string(ov.error())));
    auto merged = merge_overlay(doc, *ov);
    if (!merged) return std::unexpected(merged.error());
    doc = std::move(*merged);
    overlay = true;
  }
  GameManifest m;
  try {
    m = read_manifest(doc);
  } catch (const ManifestError& e) {
    return std::unexpected(make_error(ExitCode::manifest_invalid, e.what()));
  }
  if (m.id != id)
    return std::unexpected(make_error(ExitCode::manifest_invalid, "manifest.id '" + m.id + "' does not match the file name"));
  if (auto v = validate_manifest(m); !v) return std::unexpected(v.error());
  m.overlay_applied = overlay;
  return m;
}

json::Value to_json(const GameManifest& m) {
  Value root = Value::object();
  root["schema"] = m.schema;
  root["id"] = m.id;
  root["display_name"] = m.display_name;
  root["d3d_api"] = m.d3d_api;
  root["overlay_applied"] = m.overlay_applied;
  Value stores = Value::object();
  for (const StoreEntry& s : m.stores) {
    Value e = Value::object();
    e["app_id"] = s.app_id;
    e["provenance"] = to_string(s.provenance);
    e["source"] = s.source;
    stores[s.store] = std::move(e);
  }
  root["stores"] = std::move(stores);
  Value pm = Value::object();
  Value names = Value::array();
  for (const std::string& n : m.process_match.image_names) names.push(n);
  pm["image_names"] = std::move(names);
  pm["provenance"] = to_string(m.process_match.provenance);
  pm["fallback"] = m.process_match.fallback;
  root["process_match"] = std::move(pm);
  Value ac = Value::object();
  ac["vendor"] = m.anti_cheat.vendor;
  ac["kernel"] = m.anti_cheat.kernel;
  ac["max_tier"] = tier_name(m.anti_cheat.max_tier);
  root["anti_cheat"] = std::move(ac);
  Value files = Value::array();
  for (const SettingsFile& f : m.settings_files) {
    Value e = Value::object();
    e["role"] = f.role;
    e["format"] = to_string(f.format);
    e["path"] = f.path;
    e["provenance"] = to_string(f.provenance);
    files.push(std::move(e));
  }
  root["settings_files"] = std::move(files);
  Value knobs = Value::object();
  for (const Knob& k : m.knobs) {
    Value e = Value::object();
    e["file"] = k.file;
    e["locator"] = k.locator;
    e["type"] = to_string(k.type);
    if (k.range) {
      Value r = Value::array();
      r.push(k.range->first);
      r.push(k.range->second);
      e["range"] = std::move(r);
    } else {
      Value vals = Value::array();
      for (const Value& v : k.values) vals.push(v.clone());
      e["values"] = std::move(vals);
    }
    e["default"] = k.default_value.clone();
    e["provenance"] = to_string(k.provenance);
    e["writable"] = writable(k.provenance);
    knobs[k.name] = std::move(e);
  }
  root["knobs"] = std::move(knobs);
  Value modes = Value::object();
  for (const LaunchMode& l : m.launch_modes) {
    Value e = Value::object();
    e["kind"] = to_string(l.kind);
    e["default"] = l.is_default;
    modes[l.name] = std::move(e);
  }
  root["launch_modes"] = std::move(modes);
  Value b = Value::object();
  b["kind"] = to_string(m.benchmark.kind);
  b["measure_unit"] = m.benchmark.measure_unit;
  b["window"] = m.benchmark.window;
  root["benchmark"] = std::move(b);
  Value c = Value::object();
  c["preferred"] = to_string(m.capture.preferred);
  c["fallback"] = to_string(m.capture.fallback);
  root["capture"] = std::move(c);
  return root;
}

// ---- path templates -------------------------------------------------------------------------------------------

PathContext system_path_context(const std::filesystem::path& bin_dir) {
  PathContext ctx;
  if (auto d = vi::fs::known_folder(vi::fs::KnownFolder::Documents)) ctx.documents = *d;
  if (auto d = vi::fs::known_folder(vi::fs::KnownFolder::LocalAppData)) ctx.local_app_data = *d;
  try {
    ctx.data_dir = vi::fs::data_dir();
  } catch (const std::exception&) {
  }
  ctx.bin_dir = bin_dir;
  return ctx;
}

std::expected<std::string, std::string> expand_template(std::string_view text, const PathContext& ctx) {
  std::string out;
  size_t i = 0;
  while (i < text.size()) {
    const char c = text[i];
    if (c != '{') {
      if (c == '}') return std::unexpected("template: unmatched '}'");
      out.push_back(c);
      ++i;
      continue;
    }
    const size_t close = text.find('}', i);
    if (close == std::string_view::npos) return std::unexpected("template: unmatched '{'");
    const std::string name(text.substr(i + 1, close - i - 1));
    auto path_of = [&](const std::optional<std::filesystem::path>& p) -> std::expected<std::string, std::string> {
      if (!p) return std::unexpected("template placeholder {" + name + "} is not available");
      return vi::to_utf8(p->generic_wstring());
    };
    std::expected<std::string, std::string> rep = std::unexpected(std::string());
    if (name == "KNOWNFOLDER:Documents") rep = path_of(ctx.documents);
    else if (name == "KNOWNFOLDER:LocalAppData") rep = path_of(ctx.local_app_data);
    else if (name == "DATA_DIR") rep = path_of(ctx.data_dir);
    else if (name == "BIN_DIR") rep = path_of(ctx.bin_dir);
    else if (name == "RUN_DIR" || name == "run_dir") rep = path_of(ctx.run_dir);
    else if (auto it = ctx.vars.find(name); it != ctx.vars.end()) rep = it->second;
    else return std::unexpected("template placeholder {" + name + "} is unknown");
    if (!rep) return std::unexpected(rep.error());
    out += *rep;
    i = close + 1;
  }
  return out;
}

std::expected<std::filesystem::path, std::string> expand_path(std::string_view text, const PathContext& ctx) {
  auto s = expand_template(text, ctx);
  if (!s) return std::unexpected(s.error());
  return std::filesystem::path(vi::to_wide(*s)).lexically_normal();
}

// ---- launch mode ----------------------------------------------------------------------------------------------

std::expected<const LaunchMode*, TuneError> select_launch_mode(const GameManifest& m, std::string_view name,
                                                               bool elevated) {
  const LaunchMode* l = name.empty() ? m.default_launch_mode() : m.find_launch_mode(name);
  if (!l)
    return std::unexpected(make_error(ExitCode::usage, name.empty() ? "manifest '" + m.id + "' has no default launch mode"
                                                                    : "unknown launch mode '" + std::string(name) + "'"));
  if (l->kind == LaunchKind::ForbiddenForSweeps)
    return std::unexpected(make_error(ExitCode::usage, "launch mode '" + l->name + "' is forbidden for sweeps" +
                                                           (l->reason.empty() ? std::string() : ": " + l->reason)));
  if (elevated && l->kind != LaunchKind::Manual)
    return std::unexpected(make_error(ExitCode::elevated_launch,
                                      "the process token is elevated: only a manual launch is allowed (launch mode '" +
                                          l->name + "' is " + to_string(l->kind) + ")"));
  if (l->kind == LaunchKind::Direct && m.anti_cheat.kernel)
    return std::unexpected(make_error(ExitCode::manifest_invalid, "direct launch of a kernel anti-cheat title"));
  return l;
}

// ---- knob values ----------------------------------------------------------------------------------------------

std::expected<void, std::string> check_knob_value(const Knob& k, const Value& v) {
  switch (k.type) {
    case KnobType::Enum:
      for (const Value& e : k.values)
        if (e == v) return {};
      return std::unexpected("value " + v.dump(0) + " is not one of the knob's values");
    case KnobType::Number: {
      const auto d = v.is_number() ? v.as_double() : std::nullopt;
      if (!d || !std::isfinite(*d)) return std::unexpected("value must be a finite number");
      if (k.range && (*d < k.range->first || *d > k.range->second))
        return std::unexpected("value " + v.dump(0) + " is out of range");
      return {};
    }
    case KnobType::Integer: {
      const auto i = v.as_int64();
      if (!i) return std::unexpected("value must be an integer");
      if (k.range && (static_cast<double>(*i) < k.range->first || static_cast<double>(*i) > k.range->second))
        return std::unexpected("value " + v.dump(0) + " is out of range");
      return {};
    }
  }
  return std::unexpected("unknown knob type");
}

std::expected<void, TuneError> validate_delta(const GameManifest& m, const SettingsDelta& delta) {
  for (const auto& [name, value] : delta) {
    const Knob* k = m.find_knob(name);
    if (!k) return std::unexpected(make_error(ExitCode::usage, "unknown knob '" + name + "'"));
    if (!writable(k->provenance))
      return std::unexpected(make_error(ExitCode::usage, "knob '" + name + "' is read-only (provenance " +
                                                             to_string(k->provenance) +
                                                             "; only in-tree or observed-on-this-machine knobs are written)"));
    if (auto c = check_knob_value(*k, value); !c)
      return std::unexpected(make_error(ExitCode::usage, "knob '" + name + "': " + c.error()));
  }
  return {};
}

std::expected<Value, std::string> parse_knob_value(const Knob& k, std::string_view text) {
  if (k.type == KnobType::Enum) {
    for (const Value& e : k.values) {
      if (const std::string* s = e.as_string(); s && *s == text) return e.clone();
      if (!e.is_string() && e.dump(0) == text) return e.clone();
    }
    return std::unexpected("'" + std::string(text) + "' is not one of the knob's values");
  }
  json::ParseOptions po;
  auto v = json::parse(text, po);
  if (!v || !v->is_number()) return std::unexpected("'" + std::string(text) + "' is not a JSON number");
  if (auto c = check_knob_value(k, *v); !c) return std::unexpected(c.error());
  return std::move(*v);
}

// ---- knobs_from -----------------------------------------------------------------------------------------------

std::expected<std::vector<std::string>, TuneError> apply_cli_schema(GameManifest& m, const Value& schema) {
  auto bad = [](std::string msg) {
    return std::unexpected(make_error(ExitCode::manifest_invalid, "settings schema: " + std::move(msg)));
  };
  if (!schema.is_object()) return bad("not a JSON object");
  const Value* ver = schema.find("schema_version");
  if (!ver || ver->as_int64() != std::optional<int64_t>(1)) return bad("schema_version must be 1");
  const Value* keys = schema.find("keys");
  if (!keys || !keys->as_array()) return bad("'keys' must be an array");
  std::string file_role = m.knobs_from ? m.knobs_from->file : std::string();
  if (file_role.empty())
    for (const SettingsFile& f : m.settings_files)
      if (f.format == SettingsFormat::JsonPointer) {
        file_role = f.role;
        break;
      }
  if (file_role.empty()) return bad("the manifest has no json_pointer settings file for the schema's keys");
  std::vector<std::string> notes;
  for (const Value& key : *keys->as_array()) {
    const Value* name = key.find("name");
    const Value* type = key.find("type");
    if (!name || !name->as_string() || !type || !type->as_string()) return bad("every key needs 'name' and 'type'");
    const std::string& n = *name->as_string();
    if (m.find_knob(n)) continue;  // the manifest's own definition wins
    Knob k;
    k.name = n;
    k.file = file_role;
    k.locator = "/" + n;
    if (const Value* jp = key.find("json_pointer"); jp && jp->as_string()) k.locator = *jp->as_string();
    k.provenance = Provenance::InTree;
    k.source = "settings schema printed by the title's executable (knobs_from cli_schema)";
    if (const Value* d = key.find("description"); d && d->as_string()) k.description = *d->as_string();
    const std::string& t = *type->as_string();
    if (t == "number" || t == "integer") {
      const Value* range = key.find("range");
      if (!range || !range->as_array() || range->as_array()->size() != 2) return bad("key '" + n + "' needs range [min,max]");
      const auto lo = (*range->as_array())[0].as_double();
      const auto hi = (*range->as_array())[1].as_double();
      if (!lo || !hi || *lo > *hi) return bad("key '" + n + "' has an invalid range");
      k.type = t == "number" ? KnobType::Number : KnobType::Integer;
      k.range = std::make_pair(*lo, *hi);
    } else if (t == "enum") {
      k.type = KnobType::Enum;
      const Value* fb = key.find("feature_backed");
      const bool feature_backed = fb && fb->as_bool() == std::optional<bool>(true);
      if (feature_backed) {
        const Value* values = key.find("values");
        if (!values || !values->as_array()) return bad("feature-backed key '" + n + "' needs 'values'");
        for (const Value& fv : *values->as_array()) {
          const Value* vn = fv.find("name");
          const Value* av = fv.find("available");
          if (!vn || !vn->as_string()) return bad("key '" + n + "': value without a name");
          if (av && av->as_bool() == std::optional<bool>(false)) {
            const Value* reason = fv.find("reason");
            notes.push_back("knob " + n + " value '" + *vn->as_string() + "' unavailable" +
                            (reason && reason->as_string() ? ": " + *reason->as_string() : std::string()));
            continue;
          }
          k.values.emplace_back(*vn->as_string());
        }
      } else {
        const Value* en = key.find("enum");
        if (!en || !en->as_array()) return bad("enum key '" + n + "' needs 'enum'");
        for (const Value& e : *en->as_array()) k.values.push_back(e.clone());
      }
      if (k.values.empty()) {
        notes.push_back("knob " + n + " has no available value: left out");
        continue;
      }
    } else {
      return bad("key '" + n + "' has unknown type '" + t + "'");
    }
    if (const Value* d = key.find("default")) {
      k.default_value = d->clone();
      if (auto c = check_knob_value(k, k.default_value); !c) {
        notes.push_back("knob " + n + " default not in its own value set: " + c.error());
        k.default_value = Value();
      }
    }
    m.knobs.push_back(std::move(k));
  }
  return notes;
}

std::expected<std::vector<std::string>, TuneError> load_knobs_from(GameManifest& m, IProcessLauncher& launcher,
                                                                   const PathContext& ctx) {
  if (!m.knobs_from) return std::vector<std::string>{};
  const LaunchMode* l = m.knobs_from->launch_mode.empty() ? m.default_launch_mode()
                                                          : m.find_launch_mode(m.knobs_from->launch_mode);
  if (!l || l->kind != LaunchKind::Direct)
    return std::unexpected(make_error(ExitCode::manifest_invalid, "knobs_from needs a direct launch mode"));
  auto exe = expand_path(l->exe, ctx);
  if (!exe) return std::unexpected(make_error(ExitCode::manifest_invalid, "knobs_from exe: " + exe.error()));
  std::wstring args;
  for (const std::string& a : m.knobs_from->args) {
    auto e = expand_template(a, ctx);
    if (!e) return std::unexpected(make_error(ExitCode::manifest_invalid, "knobs_from args: " + e.error()));
    if (!args.empty()) args += L' ';
    args += vi::to_wide(*e);
  }
  constexpr std::chrono::milliseconds kSchemaCommandTimeout{60000};
  auto out = launcher.run_for_stdout(*exe, args, kSchemaCommandTimeout);
  if (!out) return std::unexpected(make_error(ExitCode::failure, "knobs_from command failed: " + out.error()));
  json::ParseOptions po;
  auto doc = json::parse(*out, po);
  if (!doc) return std::unexpected(make_error(ExitCode::manifest_invalid, "knobs_from output: " + json::to_string(doc.error())));
  return apply_cli_schema(m, *doc);
}

}  // namespace vi::tune
