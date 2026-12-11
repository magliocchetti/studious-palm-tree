#pragma once
// Game manifests: config/games/<id>.json (schema v1) + an optional git-ignored learn-mode overlay <id>.local.json.
// docs/PHASE1_DESIGN.md "tune_core" (a). One generic adapter reads these, so a new title needs a manifest, not code.
//
// Parsing: vi::json::parse with duplicate keys rejected; an unknown key at any level is an error.
//
// Provenance (every fact and knob carries one):
//   in-tree                   defined by this repository (e.g. the stand-in renderer's own settings schema)
//   documented                stated by a cited public source ("source" is required); facts only, never writable
//   observed-on-this-machine  recorded by learn mode on this machine (overlay)
//   unverified                a lead without confirmation ("source" required when one exists); read-only
// WRITE plans may only touch knobs whose provenance is in-tree or observed-on-this-machine (design loader rule).
//
// Loader rules (design): kernel anti-cheat combined with any direct launch mode, or with max_tier above T2, is
// rejected; a forbidden_for_sweeps launch mode can never be selected (nor be the default).
//
// Path templates: {KNOWNFOLDER:Documents}, {KNOWNFOLDER:LocalAppData} (SHGetKnownFolderPath through vi::fs, so a
// OneDrive-redirected Documents folder resolves correctly), {DATA_DIR} (vi::fs::data_dir), {BIN_DIR} (directory of
// the vi_tune executables), {RUN_DIR}; launch arguments additionally take {frames}, {warmup_frames}, {seconds},
// {run_dir}.
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vi/core/json.h"
#include "vi/procctl/procctl.h"
#include "vi/tune/error.h"
#include "vi/tune/interfaces.h"

namespace vi::tune {

inline constexpr int kManifestSchema = 1;

enum class Provenance : uint8_t { InTree, Documented, ObservedOnThisMachine, Unverified };
const char* to_string(Provenance p);  // "in-tree", "documented", "observed-on-this-machine", "unverified"
std::optional<Provenance> provenance_from_string(std::string_view s);
// Only in-tree and observed-on-this-machine knobs may be written.
inline bool writable(Provenance p) { return p == Provenance::InTree || p == Provenance::ObservedOnThisMachine; }

enum class SettingsFormat : uint8_t { JsonPointer, XmlValueAttr, Binary };
const char* to_string(SettingsFormat f);  // "json_pointer", "xml_value_attr", "binary"
std::optional<SettingsFormat> settings_format_from_string(std::string_view s);

enum class LaunchKind : uint8_t { Direct, Uri, Manual, ForbiddenForSweeps };
const char* to_string(LaunchKind k);  // "direct", "uri", "manual", "forbidden_for_sweeps"

enum class BenchmarkKind : uint8_t { Cli, MenuOnly, None };
const char* to_string(BenchmarkKind k);  // "cli", "menu_only", "none"

enum class KnobType : uint8_t { Number, Integer, Enum };
const char* to_string(KnobType t);  // "number", "integer", "enum"

struct StoreEntry {
  std::string store;   // "steam", "epic", "rockstar", ...
  std::string app_id;  // "" = unknown
  Provenance provenance = Provenance::Unverified;
  std::string source;
};

struct InstallRule {
  std::string kind;   // "bin_dir" | "path" | "steam_app"
  std::string value;  // template / app id
  Provenance provenance = Provenance::Unverified;
  std::string source;
};

struct ProcessMatch {
  std::vector<std::string> image_names;  // empty = unknown (learn mode)
  Provenance provenance = Provenance::Unverified;
  std::string source;
  std::string fallback = "none";  // "none" | "launched_process" (the direct child itself)
};

struct AntiCheat {
  std::string vendor = "none";
  bool kernel = false;
  std::vector<std::string> forbidden_in_game_dir;
  procctl::Tier max_tier = procctl::Tier::T3_SetInformation;
  Provenance provenance = Provenance::InTree;
  std::string source;
};

struct SettingsFile {
  std::string role;
  SettingsFormat format = SettingsFormat::JsonPointer;
  std::string path;  // template
  Provenance provenance = Provenance::Unverified;
  std::string source;
};

struct Knob {
  std::string name;
  std::string file;     // settings file role
  std::string locator;  // json pointer, or xml locator ("Name", "Name[2]", "Name@attr")
  KnobType type = KnobType::Enum;
  std::vector<json::Value> values;                  // Enum
  std::optional<std::pair<double, double>> range;   // Number / Integer, inclusive
  json::Value default_value;                        // null = unknown
  Provenance provenance = Provenance::Unverified;
  std::string source;
  std::string description;
};

struct KnobsFrom {
  std::string kind = "cli_schema";
  std::vector<std::string> args;
  std::string launch_mode;  // whose exe prints the schema ("" = the default mode)
  std::string file;         // settings file role the keys live in ("" = the first json_pointer file)
};

struct LaunchMode {
  std::string name;
  LaunchKind kind = LaunchKind::Manual;
  bool is_default = false;
  std::string exe;                // direct: template
  std::vector<std::string> args;  // direct: templates
  std::string uri;                // uri
  std::string note;
  std::string reason;             // forbidden_for_sweeps: why
};

struct Benchmark {
  BenchmarkKind kind = BenchmarkKind::None;
  std::string measure_unit = "seconds";  // "frames" (cli fixed-work benchmarks) | "seconds"
  // How an ETW capture finds the measured frames of a fixed-work benchmark (measure_unit "frames"):
  //   "trailing_frames" (default): the LAST `frames` application frames. Right only when the title keeps presenting
  //     after its measured frames: a capture never reports a swap chain's final displayed present
  //     (vi/capture/capture.h EtwPresentCapture::stop).
  //   "app_frame_id": the title tags frame i (warm-up included, from 0) with Intel-PresentMon provider frame id i, so
  //     the window is the application frames with id in [warmup_frames, warmup_frames + frames), by identity.
  std::string window = "trailing_frames";
  json::Value null_workload;             // object: knob -> value (the noise-floor configuration); null = none
  std::string result_parser;             // registered parser name ("" = none)
  double timeout_s = 900;
  std::string note;
};

struct CapturePolicy {
  CaptureMode preferred = CaptureMode::Etw;
  CaptureMode fallback = CaptureMode::None;
};

struct GameManifest {
  int schema = kManifestSchema;
  std::string id;
  std::string display_name;
  std::string d3d_api;  // "d3d12" | "d3d11" | "" (unknown)
  std::vector<std::string> notes;
  std::vector<StoreEntry> stores;
  std::vector<InstallRule> install_discovery;
  ProcessMatch process_match;
  std::vector<std::string> launcher_images;
  AntiCheat anti_cheat;
  std::vector<SettingsFile> settings_files;
  std::vector<Knob> knobs;  // manifest order, then knobs_from additions
  std::optional<KnobsFrom> knobs_from;
  std::vector<LaunchMode> launch_modes;
  Benchmark benchmark;
  CapturePolicy capture;
  std::vector<std::pair<std::string, std::string>> artifacts;  // name -> path template
  std::vector<std::string> learnable;                          // top-level fields an overlay may fill
  bool overlay_applied = false;

  const Knob* find_knob(std::string_view name) const;
  const SettingsFile* find_file(std::string_view role) const;
  const LaunchMode* find_launch_mode(std::string_view name) const;
  const LaunchMode* default_launch_mode() const;
  size_t writable_knob_count() const;
};

// Parses and validates one manifest document. `expected_id` (when non-empty) must equal the id.
std::expected<GameManifest, TuneError> parse_manifest(std::string_view json_text, std::string_view expected_id = {});
// Validation alone (parse_manifest calls it).
std::expected<void, TuneError> validate_manifest(const GameManifest& m);

// Deep-merges a learn-mode overlay into the base manifest JSON (design: "may only fill fields marked learnable"):
// the overlay's schema and id must match; every other top-level key must be in the base's "learnable" list; every
// knob / settings file / process_match it carries must have provenance observed-on-this-machine; it may not replace
// an in-tree knob. Objects merge recursively, arrays and scalars are replaced.
std::expected<json::Value, TuneError> merge_overlay(const json::Value& base, const json::Value& overlay);

// config/games/<id>.json (+ <id>.local.json when present) through `fs`.
std::expected<GameManifest, TuneError> load_manifest(IFileSystem& fs, const std::filesystem::path& games_dir,
                                                     std::string_view id);
json::Value to_json(const GameManifest& m);

// ---- path templates ---------------------------------------------------------------------------------------------
struct PathContext {
  std::optional<std::filesystem::path> documents;
  std::optional<std::filesystem::path> local_app_data;
  std::optional<std::filesystem::path> data_dir;
  std::optional<std::filesystem::path> bin_dir;
  std::optional<std::filesystem::path> run_dir;
  std::map<std::string, std::string> vars;  // {frames}, {warmup_frames}, {seconds}, ...
};
// Known folders through vi::fs::known_folder, the data dir through vi::fs::data_dir (no directory is created).
PathContext system_path_context(const std::filesystem::path& bin_dir);
// Replaces every {NAME} placeholder; an unknown or unavailable placeholder is an error naming the placeholder.
std::expected<std::string, std::string> expand_template(std::string_view text, const PathContext& ctx);
std::expected<std::filesystem::path, std::string> expand_path(std::string_view text, const PathContext& ctx);

// ---- launch-mode selection --------------------------------------------------------------------------------------
// `name` empty = the default mode. A forbidden_for_sweeps mode is never returned (exit usage), and an elevated
// token may only use a manual mode (exit elevated_launch). An unknown elevation state counts as elevated.
std::expected<const LaunchMode*, TuneError> select_launch_mode(const GameManifest& m, std::string_view name,
                                                               bool elevated);

// ---- knobs_from: cli_schema -------------------------------------------------------------------------------------
// Adds one in-tree knob per key of a `--dump-settings-schema` document ({schema_version, keys:[{name, type,
// range|enum, default, feature_backed, json_pointer?, values:[{name, available, reason}]}]}). Feature-backed enum
// values that report available=false are left out (listed in the returned notes). Keys the manifest already declares
// keep the manifest's definition.
std::expected<std::vector<std::string>, TuneError> apply_cli_schema(GameManifest& m, const json::Value& schema);
// Runs the knobs_from command through `launcher` (a direct launch: never while elevated) and applies it.
std::expected<std::vector<std::string>, TuneError> load_knobs_from(GameManifest& m, IProcessLauncher& launcher,
                                                                   const PathContext& ctx);

// ---- settings deltas --------------------------------------------------------------------------------------------
using SettingsDelta = std::vector<std::pair<std::string, json::Value>>;  // knob -> new value, applied in order

// Checks a value against the knob's type and range / values.
std::expected<void, std::string> check_knob_value(const Knob& k, const json::Value& v);
// Every knob exists, is writable (provenance) and every value is legal. Exit usage on failure.
std::expected<void, TuneError> validate_delta(const GameManifest& m, const SettingsDelta& delta);
// "k=v" text -> typed value for knob k (numbers as strict JSON numbers, enum values verbatim or as JSON).
std::expected<json::Value, std::string> parse_knob_value(const Knob& k, std::string_view text);

}  // namespace vi::tune
