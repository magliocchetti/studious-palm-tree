#pragma once
// Settings write plans and the journaled settings transaction (docs/PHASE1_DESIGN.md "tune_core" (b), (c)).
//
// Plan (no side effects): for every settings file of the manifest whose path is not "unverified", read the bytes and
// sha256; files with knob changes get the edited bytes ("after") built by the format's editor:
//   json_pointer    RFC 6901 edits on a clone() of the document (vi/tune/json_pointer.h)
//   xml_value_attr  byte-preserving value-attribute replacement (vi/tune/xml_editor.h)
//   binary          snapshot and restore only (never edited)
// Every other file is a snapshot: journaled and restored if the game changed it during the run.
//
// Transaction, per file and in plan order (journal BEFORE change):
//   1. read bytes + sha256; refuse when they differ from the plan (the file changed since planning)
//   2. UndoJournal.record("settings_file", path, before{existed, sha256, size, backup}, after{sha256, ...})
//   3. copy the backup: <backup_dir>/<sha256>.bak (content-addressed; vi::fs::atomic_write through IFileSystem)
//   4. atomic_write the new bytes (written files only)
//   5. re-read and verify the sha256 (a mismatch restores at once and fails the transaction)
// Precondition: no process matches process_match or a launcher image (exit game_running).
// Restore (reverse order): writes the backup atomically when the current bytes differ from "before", re-reads and
// verifies, then marks the journal entry restored. A file that did not exist before is removed again.
// OneDrive: a file under the OneDrive root (vi::fs::is_under_onedrive) is flagged in the plan; the post-write verify
// and the post-run drift check catch sync races, they cannot prevent them.
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/error.h"
#include "vi/tune/interfaces.h"
#include "vi/tune/manifest.h"

namespace vi::tune {

inline constexpr std::string_view kJournalKindSettingsFile = "settings_file";

struct KnobChange {
  std::string knob;
  std::string locator;
  json::Value old_value;  // null when the value was absent / unreadable
  json::Value new_value;
};

struct FileWrite {
  std::string role;
  std::filesystem::path path;
  SettingsFormat format = SettingsFormat::JsonPointer;
  bool existed = false;
  bool write = false;  // false: snapshot / restore only
  std::string before, after;  // bytes (after == before for snapshots)
  std::string before_sha256, after_sha256;
  std::vector<KnobChange> changes;
  bool on_onedrive = false;
};

struct WritePlan {
  std::string game_id;
  std::vector<FileWrite> files;
  std::vector<std::string> warnings;
  size_t writes() const;
  // Hashes and changes; files by role + file name only (no absolute user paths).
  json::Value to_json() const;
  // Dry-run text: per written file the changed knobs and a line diff of the text formats.
  std::string describe() const;
};

struct KnobReading {
  std::string knob;
  json::Value value;  // null when unreadable
  std::string error;
};
// Current value of every knob (read-only). A settings file whose path is "unverified" is never read: its knobs carry
// an error instead of a value (the same rule as plan_settings).
std::vector<KnobReading> read_knobs(const GameManifest& m, IFileSystem& fs, const PathContext& ctx);

std::expected<WritePlan, TuneError> plan_settings(const GameManifest& m, const SettingsDelta& delta, IFileSystem& fs,
                                                  const PathContext& ctx);

// Processes whose image matches process_match.image_names or launcher_images (case-insensitive, ".exe" optional).
std::vector<ProcessEntry> matching_processes(const GameManifest& m, const std::vector<ProcessEntry>& snapshot);

struct DriftEntry {
  std::string role;
  std::string file_name;
  std::string expected_sha256;
  std::string actual_sha256;  // empty when unreadable / missing
  std::string error;
};

// Test seam: called after each step of apply() ("recorded", "backed_up", "written") so a crash can be simulated
// between any two steps.
struct TxnHooks {
  std::function<void(std::string_view stage, const FileWrite& file)> on_stage;
};

class SettingsTxn {
 public:
  SettingsTxn(UndoJournal& journal, std::shared_ptr<IFileSystem> fs, std::filesystem::path backup_dir,
              TxnHooks hooks = {});
  ~SettingsTxn();  // restore() when still applied (errors are logged)
  SettingsTxn(const SettingsTxn&) = delete;
  SettingsTxn& operator=(const SettingsTxn&) = delete;

  // `running` = matching_processes() of a fresh snapshot: non-empty refuses with exit game_running.
  std::expected<void, TuneError> apply(const WritePlan& plan, const std::vector<ProcessEntry>& running);
  // Re-reads every WRITTEN file and reports bytes that differ from the plan's "after".
  std::vector<DriftEntry> check_drift() const;
  std::expected<void, TuneError> restore();
  bool applied() const { return !entries_.empty(); }
  const WritePlan& plan() const { return plan_; }

 private:
  struct Applied {
    size_t file_index = 0;
    uint64_t journal_id = 0;
  };
  UndoJournal& journal_;
  std::shared_ptr<IFileSystem> fs_;
  std::filesystem::path backup_dir_;
  TxnHooks hooks_;
  WritePlan plan_;
  std::vector<Applied> entries_;
};

// Restorer for kind "settings_file" (journal recovery after a crash): see the restore rule above.
std::expected<void, std::string> restore_settings_file_entry(const JournalEntry& entry, IFileSystem& fs);
void register_settings_file_restorer(UndoJournal& journal, std::shared_ptr<IFileSystem> fs);

// Default backup directory: vi::fs::data_dir() / "tune" / "backups".
std::filesystem::path default_backup_dir();

}  // namespace vi::tune
