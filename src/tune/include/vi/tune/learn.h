#pragma once
// Learn-mode primitives (docs/PHASE1_DESIGN.md "tune_core" (e)). Read-only: nothing here writes a game file; the only
// output is a PROPOSED overlay (config/games/<id>.local.json, git-ignored) with provenance observed-on-this-machine.
//
// ProcessObserver: takes a Toolhelp baseline, then (while the owner launches the game from its launcher) polls for
//   new processes, samples the foreground window, and optionally runs a short capture of every process; candidates
//   are new processes that came to the foreground and/or presented frames, with image, path, file version and the
//   launcher chain (Toolhelp parent links; no handle is held).
// SettingsDiff: a bounded recursive snapshot (sha256 per file) of candidate roots; after the owner changes ONE setting
//   in the game and quits, diff() reports the changed files and, for XML, the element's local name, occurrence and
//   old / new value attribute (JSON files: the changed JSON pointers).
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/tune/adapter.h"
#include "vi/tune/error.h"
#include "vi/tune/interfaces.h"
#include "vi/tune/manifest.h"
#include "vi/tune/xml_editor.h"

namespace vi::tune {

// ---- ProcessObserver --------------------------------------------------------------------------------------------
struct ProcessObservation {
  ProcessEntry entry;
  ProcessDetails details;               // path + file version when readable (short-lived T1 handle)
  bool came_to_foreground = false;
  bool presented_frames = false;        // seen by the capture (when one ran)
  std::vector<ProcessEntry> launcher_chain;  // Toolhelp parents, nearest first (unvalidated: PIDs can be reused)
  json::Value to_json() const;          // image name, file version, chain (no paths: they can contain the user name)
};

struct ObserveConfig {
  double seconds = 30;
  uint32_t sample_ms = 500;
  bool capture = true;  // run a capture of every process (ETW needs Performance Log Users; skipped when unavailable)
};

class ProcessObserver {
 public:
  explicit ProcessObserver(Services& services);
  void baseline();
  // Candidates, best first (foreground + presenting, then foreground, then presenting).
  std::vector<ProcessObservation> observe(const ObserveConfig& cfg);

 private:
  Services& s_;
  std::vector<ProcessEntry> base_;
};

// ---- SettingsDiff -----------------------------------------------------------------------------------------------
struct SnapshotLimits {
  size_t max_depth = 4;
  size_t max_files = 4000;
  uint64_t max_file_bytes = uint64_t{64} << 20;     // larger files are listed by size only (no hash)
  uint64_t max_content_bytes = uint64_t{1} << 20;   // text contents kept for attribute / value diffs
};

struct FileSnap {
  std::filesystem::path path;
  uint64_t size = 0;
  std::string sha256;                   // empty when over max_file_bytes or unreadable
  std::optional<std::string> content;   // small .xml / .json / .cfg / .ini files only
};

struct DirSnapshot {
  std::vector<FileSnap> files;  // sorted by path
  bool truncated = false;       // max_files reached
};

DirSnapshot snapshot_roots(IFileSystem& fs, const std::vector<std::filesystem::path>& roots,
                           const SnapshotLimits& limits = {});

struct JsonChange {
  std::string pointer;
  json::Value old_value, new_value;  // null when absent
};

struct FileDiff {
  std::filesystem::path path;
  std::string kind;    // "changed", "added", "removed"
  std::string format;  // "xml_value_attr", "json_pointer" or "binary" (from the content, not the extension)
  std::vector<xml::AttrChange> xml_changes;
  std::vector<JsonChange> json_changes;
};

std::vector<FileDiff> diff_snapshots(const DirSnapshot& before, const DirSnapshot& after);

// {KNOWNFOLDER:Documents}/... or {KNOWNFOLDER:LocalAppData}/... when the path lies under one of them, otherwise the
// generic path.
std::string templated_path(const std::filesystem::path& p, const PathContext& ctx);

// ---- proposed overlays ------------------------------------------------------------------------------------------
// process_match + launcher_images from an observation.
json::Value overlay_for_process(const std::string& game_id, const ProcessObservation& obs);
// Settings files are matched by role when overlays merge (combine_overlays, merge_overlay), so a role names exactly one
// file in a learn session. The files the session already knows: the manifest's (base + existing overlay) and those in
// the session's proposed overlay, in that order.
struct KnownSettingsFile {
  std::string role;
  std::string path;  // template
};
std::vector<KnownSettingsFile> known_settings_files(const GameManifest& m, const json::Value& session_overlay);
// The role of the known file that `file` is (same path after template expansion; Windows paths compare
// case-insensitively), if any. A file with a known role reuses it; a new file must take a role no known file has.
std::optional<std::string> role_of_file(const std::vector<KnownSettingsFile>& known, const std::filesystem::path& file,
                                        const PathContext& ctx);

// One knob from a diff in which the owner changed exactly ONE setting: the file becomes settings file `role` and the
// single changed XML attribute / JSON value becomes knob `knob_name` with values [old, new]. Refused when the diff does
// not contain exactly one changed value.
std::expected<json::Value, TuneError> overlay_for_knob(const std::string& game_id, const std::string& knob_name,
                                                       const std::string& role, const FileDiff& diff,
                                                       const PathContext& ctx);
// Combines two proposed overlays (knobs and objects merge, settings files merge by role, arrays otherwise replace).
json::Value combine_overlays(const json::Value& a, const json::Value& b);
// Checks the overlay against the base manifest (merge_overlay + full validation) and writes
// <games_dir>/<id>.local.json, combined with an existing overlay. Never touches any game file.
std::expected<void, TuneError> write_overlay(IFileSystem& fs, const std::filesystem::path& games_dir,
                                             const std::string& game_id, const json::Value& overlay);

}  // namespace vi::tune
