#include "vi/refrender/settings.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <system_error>

#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/sha256.h"
#include "vi/refrender/feature.h"

namespace vi::refrender {

namespace {

using vi::json::Value;

SettingDef number_def(std::string_view name, double lo, double hi, double def, std::string_view desc) {
  SettingDef d{name, SettingType::Number, lo, hi, {}, std::nullopt, Value(def), desc};
  return d;
}
SettingDef integer_def(std::string_view name, double lo, double hi, int64_t def, std::string_view desc) {
  SettingDef d{name, SettingType::Integer, lo, hi, {}, std::nullopt, Value(static_cast<long long>(def)), desc};
  return d;
}
SettingDef enum_def(std::string_view name, std::vector<std::string_view> values, std::string_view def,
                    std::string_view desc) {
  SettingDef d{name, SettingType::Enum, 0, 0, std::move(values), std::nullopt, Value(def), desc};
  return d;
}
SettingDef feature_def(std::string_view name, FeatureKind kind, std::string_view def, std::string_view desc) {
  SettingDef d{name, SettingType::Enum, 0, 0, {}, kind, Value(def), desc};
  return d;
}

std::vector<SettingDef> build_defs() {
  std::vector<SettingDef> d;
  d.push_back(number_def("render_scale", 0.25, 1.0, 1.0,
                         "internal render extent / output extent for the native upscaler"));
  d.push_back(enum_def("output_mode", {"windowed", "borderless"}, "borderless", "window style"));
  d.push_back(integer_def("width", 0, 16384, 0, "output width in pixels; 0 = primary monitor"));
  d.push_back(integer_def("height", 0, 16384, 0, "output height in pixels; 0 = primary monitor"));
  d.push_back(integer_def("vsync", 0, 1, 1, "Present sync interval (0 allows tearing when supported)"));
  d.push_back(integer_def("max_frame_latency", 1, 3, 1, "IDXGISwapChain2::SetMaximumFrameLatency"));
  d.push_back(integer_def("frame_cap_hz", 0, 240, 0, "CPU frame cap (precise sleep, no busy-wait); 0 = off"));
  d.push_back(integer_def("object_count", 1, 200000, 20000, "instanced objects per frame"));
  d.push_back(integer_def("shading_iterations", 0, 512, 32, "noise-loop iterations per scene pixel"));
  d.push_back(integer_def("particle_count", 0, 4194304, 262144, "particles splatted per frame (compute)"));
  d.push_back(integer_def("cpu_workers", 0, 8, 3, "simulation jobs per frame (0 = main thread only)"));
  d.push_back(integer_def("cpu_sim_iterations", 0, 1000000, 2000, "serial chain steps per simulation job"));
  d.push_back(integer_def("path_frames", 600, 36000, 1800, "frames per camera-path loop"));
  d.push_back(feature_def("upscaler", FeatureKind::Upscaler, "native", "upscaler feature"));
  d.push_back(enum_def("xess_quality",
                       {"ultra_performance", "performance", "balanced", "quality", "ultra_quality",
                        "ultra_quality_plus", "aa"},
                       "balanced", "XeSS-SR quality preset (xess.h xess_quality_settings_t)"));
  d.push_back(feature_def("frame_gen", FeatureKind::PresentPath, "off", "frame generation (present path)"));
  d.push_back(feature_def("xell", FeatureKind::LatencyHook, "off", "low-latency hook"));
  d.push_back(feature_def("streaming", FeatureKind::Streamer, "off", "asset streaming"));
  d.push_back(number_def("stream_mb_per_s", 0, 2000, 200, "streaming rate when streaming is on"));
  d.push_back(enum_def("pso_cache", {"on", "off", "cold"}, "on",
                       "pipeline library: on = load/store, off = none, cold = delete it and recompile scene_ps "
                       "with a random salt so driver/OS shader caches miss too"));
  d.push_back(enum_def("barriers", {"enhanced", "legacy"}, "enhanced",
                       "ID3D12GraphicsCommandList7::Barrier or ResourceBarrier"));
  d.push_back(enum_def("pm_markers", {"on", "off"}, "on", "Intel-PresentMon application markers (ETW)"));
  d.push_back(enum_def("self_cpu_sets", {"none", "p", "e", "all"}, "none",
                       "process default CPU sets applied by the renderer itself (none = leave unchanged)"));
  d.push_back(enum_def("self_qos", {"default", "high", "eco"}, "default",
                       "process power throttling set by the renderer itself (default = leave unchanged)"));
  d.push_back(enum_def("self_priority", {"normal", "above_normal", "high"}, "normal",
                       "process priority class set by the renderer itself (normal = leave unchanged)"));
  d.push_back(integer_def("seed", 0, 4294967295.0, 1, "scene / simulation seed"));
  return d;
}

std::string number_text(double v) { return vi::json::format_double_round_trip(v); }

// Validates and normalises `v` for `def` (Number -> double, Integer -> int64, Enum -> string).
Value normalise(const SettingDef& def, const Value& v) {
  const std::string key(def.name);
  switch (def.type) {
    case SettingType::Number: {
      const std::optional<double> d = v.is_number() ? v.as_double() : std::nullopt;
      if (!d) throw SettingsError("setting '" + key + "' must be a number");
      if (!std::isfinite(*d) || *d < def.min || *d > def.max)
        throw SettingsError("setting '" + key + "' = " + number_text(*d) + " is out of range [" +
                            number_text(def.min) + ", " + number_text(def.max) + "]");
      return Value(*d);
    }
    case SettingType::Integer: {
      const auto& st = v.storage();
      int64_t i = 0;
      if (const int64_t* p = std::get_if<int64_t>(&st)) {
        i = *p;
      } else if (const uint64_t* u = std::get_if<uint64_t>(&st)) {
        if (*u > static_cast<uint64_t>(INT64_MAX)) throw SettingsError("setting '" + key + "' is out of range");
        i = static_cast<int64_t>(*u);
      } else {
        throw SettingsError("setting '" + key + "' must be an integer");
      }
      if (static_cast<double>(i) < def.min || static_cast<double>(i) > def.max)
        throw SettingsError("setting '" + key + "' = " + std::to_string(i) + " is out of range [" +
                            std::to_string(static_cast<int64_t>(def.min)) + ", " +
                            std::to_string(static_cast<int64_t>(def.max)) + "]");
      return Value(static_cast<long long>(i));
    }
    case SettingType::Enum: {
      const std::string* s = v.as_string();
      if (!s) throw SettingsError("setting '" + key + "' must be a string");
      if (s->empty()) throw SettingsError("setting '" + key + "' must not be empty");
      if (!def.feature) {
        if (std::find(def.enum_values.begin(), def.enum_values.end(), std::string_view(*s)) == def.enum_values.end()) {
          std::string allowed;
          for (std::string_view e : def.enum_values) allowed += (allowed.empty() ? "" : ", ") + std::string(e);
          throw SettingsError("setting '" + key + "' = '" + *s + "' is not one of: " + allowed);
        }
      }
      return Value(*s);
    }
  }
  throw std::logic_error("unreachable");
}

// Text form of a setting value for requirement comparison and messages.
std::string value_text(const Value& v) {
  if (const std::string* s = v.as_string()) return *s;
  if (const auto i = v.as_int64(); i && !std::holds_alternative<double>(v.storage())) return std::to_string(*i);
  if (const auto d = v.as_double()) return number_text(*d);
  return v.dump(0);
}

std::string registered_values_text(FeatureKind kind) {
  std::string out;
  for (const FeatureRegistration* r : registered_features(kind))
    out += (out.empty() ? "" : ", ") + r->traits.setting_value;
  return out.empty() ? std::string("(none)") : out;
}

}  // namespace

const char* to_string(SettingType t) {
  switch (t) {
    case SettingType::Number: return "number";
    case SettingType::Integer: return "integer";
    case SettingType::Enum: return "enum";
  }
  return "?";
}

const std::vector<SettingDef>& setting_defs() {
  static const std::vector<SettingDef> defs = build_defs();
  return defs;
}

const SettingDef* find_setting_def(std::string_view name) {
  for (const SettingDef& d : setting_defs())
    if (d.name == name) return &d;
  return nullptr;
}

Settings::Settings() {
  for (const SettingDef& d : setting_defs()) values_.emplace_back(std::string(d.name), d.default_value.clone());
}

size_t Settings::index_of(std::string_view key) const {
  for (size_t i = 0; i < values_.size(); ++i)
    if (values_[i].first == key) return i;
  return SIZE_MAX;
}

const Value& Settings::value(std::string_view key) const {
  const size_t i = index_of(key);
  if (i == SIZE_MAX) throw std::logic_error("refrender: no setting named '" + std::string(key) + "'");
  return values_[i].second;
}

double Settings::number(std::string_view key) const {
  const std::optional<double> d = value(key).as_double();
  if (!d) throw std::logic_error("refrender: setting '" + std::string(key) + "' is not a number");
  return *d;
}

int64_t Settings::integer(std::string_view key) const {
  const Value& v = value(key);
  const std::optional<int64_t> i = std::holds_alternative<double>(v.storage()) ? std::nullopt : v.as_int64();
  if (!i) throw std::logic_error("refrender: setting '" + std::string(key) + "' is not an integer");
  return *i;
}

const std::string& Settings::text(std::string_view key) const {
  const std::string* s = value(key).as_string();
  if (!s) throw std::logic_error("refrender: setting '" + std::string(key) + "' is not a string");
  return *s;
}

void Settings::set(std::string_view key, const Value& v) {
  const SettingDef* def = find_setting_def(key);
  if (!def) throw SettingsError("unknown setting '" + std::string(key) + "'");
  values_[index_of(key)].second = normalise(*def, v);
}

void Settings::set_from_text(std::string_view key, std::string_view text) {
  const SettingDef* def = find_setting_def(key);
  if (!def) throw SettingsError("unknown setting '" + std::string(key) + "'");
  if (def->type == SettingType::Enum) {
    set(key, Value(text));
    return;
  }
  vi::json::ParseOptions po;
  po.max_depth = 1;
  po.max_bytes = 64;
  const auto parsed = vi::json::parse(text, po);
  if (!parsed || !parsed->is_number())
    throw SettingsError("setting '" + std::string(key) + "': '" + std::string(text) + "' is not a number");
  set(key, *parsed);
}

Value Settings::to_json() const {
  Value o = Value::object();
  for (const auto& [k, v] : values_) o[k] = v.clone();
  return o;
}

std::string Settings::effective_sha256() const {
  vi::json::DumpOptions opt;
  opt.indent = 0;
  opt.round_trip_doubles = true;
  opt.sort_keys = true;
  return vi::sha256_hex(to_json().dump(opt));
}

Settings parse_settings(std::string_view json_text) {
  vi::json::ParseOptions po;
  po.max_depth = 8;
  po.max_bytes = size_t{1} << 20;
  po.reject_duplicate_keys = true;
  po.allow_bom = true;
  auto parsed = vi::json::parse(json_text, po);
  if (!parsed) throw SettingsError("settings file is not valid JSON: " + vi::json::to_string(parsed.error()));
  const vi::json::Object* obj = parsed->as_object();
  if (!obj) throw SettingsError("settings file must contain a JSON object");
  Settings s;
  for (const auto& [k, v] : *obj) {
    if (k == "schema_version") {
      const auto ver = std::holds_alternative<double>(v.storage()) ? std::nullopt : v.as_int64();
      if (!ver || *ver != kSettingsSchemaVersion)
        throw SettingsError("settings schema_version must be " + std::to_string(kSettingsSchemaVersion));
      continue;
    }
    s.set(k, v);
  }
  return s;
}

void apply_overrides(Settings& s, const std::vector<std::string>& overrides) {
  for (const std::string& o : overrides) {
    const size_t eq = o.find('=');
    if (eq == std::string::npos || eq == 0) throw SettingsError("--set expects key=value, got '" + o + "'");
    s.set_from_text(std::string_view(o).substr(0, eq), std::string_view(o).substr(eq + 1));
  }
}

void validate_features(const Settings& s) {
  for (FeatureKind kind : {FeatureKind::Upscaler, FeatureKind::PresentPath, FeatureKind::LatencyHook,
                           FeatureKind::Streamer}) {
    const std::string key(setting_key(kind));
    const std::string& v = s.text(key);
    const FeatureRegistration* reg = find_feature(kind, v);
    if (!reg)
      throw FeatureUnavailableError(key + "=" + v + ": no registered " + to_string(kind) +
                                    " provides it (registered values: " + registered_values_text(kind) + ")");
    const FeatureAvailability a = reg->availability();
    if (!a.available)
      throw FeatureUnavailableError(key + "=" + v + " (feature '" + reg->name + "') is unavailable: " + a.reason +
                                    " (registered values: " + registered_values_text(kind) + ")");
    for (const SettingRequirement& req : reg->traits.requirements) {
      if (!find_setting_def(req.key))
        throw std::logic_error("feature '" + reg->name + "' requires unknown setting '" + req.key + "'");
      const std::string have = value_text(s.value(req.key));
      if (have != req.value)
        throw SettingsError(key + "=" + v + " requires " + req.key + "=" + req.value + " (have " + req.key + "=" +
                            have + ")");
    }
  }
}

std::filesystem::path default_settings_path() { return vi::fs::data_dir() / "refrender" / "settings.json"; }

std::string default_settings_file_text() {
  Value o = Value::object();
  o["schema_version"] = kSettingsSchemaVersion;
  const Value defaults = Settings().to_json();
  for (const auto& [k, v] : *defaults.as_object()) o[k] = v.clone();
  vi::json::DumpOptions opt;
  opt.indent = 2;
  opt.round_trip_doubles = true;
  return o.dump(opt) + "\n";
}

LoadedSettings load_settings(const std::optional<std::filesystem::path>& explicit_path,
                             const std::vector<std::string>& overrides, bool create_default) {
  LoadedSettings out;
  out.path = explicit_path ? *explicit_path : default_settings_path();
  std::error_code ec;
  const bool exists = std::filesystem::exists(out.path, ec);
  if (!exists) {
    if (explicit_path) throw SettingsError("settings file not found: " + vi::to_utf8(out.path.filename().wstring()));
    if (create_default) {
      std::filesystem::create_directories(out.path.parent_path(), ec);
      if (auto w = vi::fs::atomic_write(out.path, default_settings_file_text()); !w)
        throw RefrenderError(kExitError, "cannot create the default settings file: " + w.error().message);
      out.file_created = true;
    }
  }
  if (exists || out.file_created) {
    auto text = vi::fs::read_file(out.path, size_t{1} << 20);
    if (!text) throw SettingsError("cannot read settings file: " + text.error().message);
    out.file_existed = exists;
    out.file_sha256 = vi::sha256_hex(*text);
    out.settings = parse_settings(*text);
  }
  apply_overrides(out.settings, overrides);
  return out;
}

Value dump_settings_schema() {
  Value root = Value::object();
  root["schema_version"] = kSettingsSchemaVersion;
  root["tool"] = "refrender";
  {
    Value f = Value::object();
    f["default_path_template"] = "{DATA_DIR}/refrender/settings.json";
    f["override_flag"] = "--settings";
    f["format"] = "json_pointer";
    f["layout"] = "flat object; every key optional (missing = default); \"schema_version\" optional, must be 1";
    f["duplicate_keys"] = "rejected (exit 4)";
    f["unknown_keys"] = "rejected (exit 4)";
    f["cli_override"] = "--set key=value";
    root["settings_file"] = std::move(f);
  }
  {
    Value e = Value::object();
    e["ok"] = kExitOk;
    e["error"] = kExitError;
    e["usage"] = kExitUsage;
    e["device_removed"] = kExitDeviceRemoved;
    e["settings_invalid"] = kExitSettingsInvalid;
    e["feature_unavailable"] = kExitFeatureUnavailable;
    root["exit_codes"] = std::move(e);
  }
  Value keys = Value::array();
  for (const SettingDef& d : setting_defs()) {
    Value k = Value::object();
    k["name"] = d.name;
    k["type"] = to_string(d.type);
    if (d.type == SettingType::Number) {
      Value r = Value::array();
      r.push(d.min);
      r.push(d.max);
      k["range"] = std::move(r);
    } else if (d.type == SettingType::Integer) {
      Value r = Value::array();
      r.push(static_cast<long long>(d.min));
      r.push(static_cast<long long>(d.max));
      k["range"] = std::move(r);
    }
    k["default"] = d.default_value.clone();
    k["feature_backed"] = d.feature.has_value();
    k["json_pointer"] = "/" + std::string(d.name);
    k["description"] = d.description;
    Value en = Value::array();
    if (d.feature) {
      k["feature_kind"] = to_string(*d.feature);
      Value values = Value::array();
      for (const FeatureRegistration* r : registered_features(*d.feature)) {
        en.push(r->traits.setting_value);
        const FeatureAvailability a = r->availability();
        Value vv = Value::object();
        vv["name"] = r->traits.setting_value;
        vv["feature"] = r->name;
        vv["available"] = a.available;
        vv["reason"] = a.reason;
        Value req = Value::array();
        for (const SettingRequirement& q : r->traits.requirements) {
          Value rq = Value::object();
          rq["key"] = q.key;
          rq["value"] = q.value;
          req.push(std::move(rq));
        }
        vv["requires"] = std::move(req);
        values.push(std::move(vv));
      }
      k["enum"] = std::move(en);
      k["values"] = std::move(values);
    } else if (d.type == SettingType::Enum) {
      for (std::string_view e : d.enum_values) en.push(e);
      k["enum"] = std::move(en);
    }
    keys.push(std::move(k));
  }
  root["keys"] = std::move(keys);
  Value feats = Value::array();
  for (const FeatureRegistration* r : registered_features()) {
    const FeatureAvailability a = r->availability();
    Value f = Value::object();
    f["kind"] = to_string(r->kind);
    f["name"] = r->name;
    f["setting_key"] = setting_key(r->kind);
    f["setting_value"] = r->traits.setting_value;
    f["available"] = a.available;
    f["reason"] = a.reason;
    f["description"] = r->traits.description;
    feats.push(std::move(f));
  }
  root["features"] = std::move(feats);
  return root;
}

}  // namespace vi::refrender
