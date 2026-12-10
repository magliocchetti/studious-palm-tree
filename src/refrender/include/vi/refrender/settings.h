#pragma once
// refrender settings: the "game settings file" that vi_tune edits (schema v1).
//
// File: {data_dir}/refrender/settings.json (vi::fs::data_dir()), overridable with --settings. A flat JSON object:
//   { "schema_version": 1, "render_scale": 1.0, "vsync": 1, ... }
// Every member is optional (a missing key keeps its default), so a partial file written by a JSON-pointer editor
// is valid. Parsing is strict: duplicate keys, an unknown key, a wrong type or a value out of range are all
// "settings invalid" (exit code 4). "schema_version", when present, must be 1.
//
// Feature-backed keys (upscaler, frame_gen, xell, streaming) take their legal values from the feature registry
// (vi/refrender/feature.h), never from this header: wave-3 features add values without touching this file. A value
// no registered feature provides, or one whose feature reports itself unavailable, is "feature unavailable"
// (exit 5, message lists the registered values); an unmet feature requirement (e.g. frame_gen=on needs xell=on)
// is "settings invalid" (exit 4).
//
// --dump-settings-schema prints dump_settings_schema(): the runtime contract vi_tune reads (no build-time
// coupling to feature names).
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vi/core/json.h"

namespace vi::refrender {

inline constexpr int kSettingsSchemaVersion = 1;

// Process exit codes of refrender.exe (design contract).
inline constexpr int kExitOk = 0;
inline constexpr int kExitError = 1;              // any other runtime failure (no device, window creation, I/O)
inline constexpr int kExitUsage = 2;              // malformed command line
inline constexpr int kExitDeviceRemoved = 3;      // GetDeviceRemovedReason is logged
inline constexpr int kExitSettingsInvalid = 4;
inline constexpr int kExitFeatureUnavailable = 5;

// Error carrying the process exit code it maps to.
class RefrenderError : public std::runtime_error {
 public:
  RefrenderError(int exit_code, const std::string& what) : std::runtime_error(what), exit_code_(exit_code) {}
  int exit_code() const { return exit_code_; }

 private:
  int exit_code_;
};

class SettingsError : public RefrenderError {
 public:
  explicit SettingsError(const std::string& what) : RefrenderError(kExitSettingsInvalid, what) {}
};

class FeatureUnavailableError : public RefrenderError {
 public:
  explicit FeatureUnavailableError(const std::string& what) : RefrenderError(kExitFeatureUnavailable, what) {}
};

enum class SettingType : uint8_t { Number, Integer, Enum };
const char* to_string(SettingType t);

enum class FeatureKind : uint8_t { Upscaler, PresentPath, LatencyHook, Streamer };

struct SettingDef {
  std::string_view name;
  SettingType type;
  double min = 0, max = 0;                    // Number / Integer (inclusive)
  std::vector<std::string_view> enum_values;  // plain Enum keys; empty for feature-backed keys
  std::optional<FeatureKind> feature;         // feature-backed: values come from the registry
  vi::json::Value default_value;
  std::string_view description;
};

// Every key of schema v1, in canonical order (the order of the schema dump and of the settings echo).
const std::vector<SettingDef>& setting_defs();
const SettingDef* find_setting_def(std::string_view name);

// Validated settings: one value per key of setting_defs(), in canonical order.
class Settings {
 public:
  // All defaults.
  Settings();

  // Typed accessors (std::logic_error on a name/type mismatch: a programming error, never user input).
  double number(std::string_view key) const;
  int64_t integer(std::string_view key) const;
  const std::string& text(std::string_view key) const;
  const vi::json::Value& value(std::string_view key) const;

  // Validates `v` for `key` (type + range / plain enum membership; feature-backed keys only need a string) and
  // stores it. Throws SettingsError.
  void set(std::string_view key, const vi::json::Value& v);
  // --set k=v: parses `text` according to the key's type (numbers as strict JSON numbers, enums verbatim).
  void set_from_text(std::string_view key, std::string_view text);

  // {"key": value, ...} in canonical order (a fresh object; never aliases internal state).
  vi::json::Value to_json() const;
  // sha256 of to_json() dumped with sorted keys, no whitespace and round-trip doubles: identifies the effective
  // configuration independently of file formatting.
  std::string effective_sha256() const;

 private:
  size_t index_of(std::string_view key) const;
  std::vector<std::pair<std::string, vi::json::Value>> values_;
};

// Parses settings file content (strict RFC 8259 JSON, duplicate keys rejected, UTF-8 BOM accepted) on top of the
// defaults. Throws SettingsError.
Settings parse_settings(std::string_view json_text);

// Applies k=v overrides in order. Throws SettingsError (unknown key, malformed "k=v", bad value).
void apply_overrides(Settings& s, const std::vector<std::string>& overrides);

// Checks feature-backed values against the feature registry: unknown/unavailable value -> FeatureUnavailableError
// (exit 5), unmet requirement -> SettingsError (exit 4).
void validate_features(const Settings& s);

struct LoadedSettings {
  Settings settings;
  std::filesystem::path path;       // file that was read (or would have been read)
  bool file_existed = false;
  bool file_created = false;        // the default file did not exist and was written with the defaults
  std::string file_sha256;          // sha256 of the file bytes as read (empty when no file was read)
};

// Default settings path: vi::fs::data_dir() / "refrender" / "settings.json".
std::filesystem::path default_settings_path();

// Loads `explicit_path` (must exist) or the default path (created with all defaults when missing, the way a game
// writes its settings file on first launch, unless create_default is false), then applies `overrides`.
// Does NOT call validate_features (the caller decides when the registry is complete).
LoadedSettings load_settings(const std::optional<std::filesystem::path>& explicit_path,
                             const std::vector<std::string>& overrides, bool create_default = true);

// Text written for a fresh default settings file (schema_version + every key with its default).
std::string default_settings_file_text();

// {schema_version, tool, settings_file{...}, exit_codes{...}, keys:[{name, type, range|enum, default,
//  feature_backed, json_pointer, description, [feature_kind, values:[{name, feature, available, reason,
//  requires}]]}], features:[...]}. Feature availability is probed (cheap, no device created).
vi::json::Value dump_settings_schema();

}  // namespace vi::refrender
