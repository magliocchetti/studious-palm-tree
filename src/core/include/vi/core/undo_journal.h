#pragma once
// Crash-safe undo journal for every change vi_tune / procctl / refrender make to the machine or to a game's
// files (settings files, power mode, process QoS, ...). Protocol, per change:
//
//   auto id = journal.record("settings_file", path, before, after);  // 1. written + flushed FIRST
//   if (!id) refuse;                                                  //    (never apply on failure)
//   apply_the_change();                                               // 2. then the change
//   ... later: put the "before" state back, then journal.mark_restored(*id) (or restore_all()).
//
// Storage: <dir>/journal.jsonl, append-only, one JSON object per line, each line written with a single
// WriteFile and FlushFileBuffers before record()/mark_restored() return. Doubles are stored in shortest
// round-trip form so "before" values restore bit-exactly.
//
// Torn tail: a crash in the middle of record() can leave a last line without its terminating '\n'. Because
// record() only returns (and the caller only applies the change) after the whole line is flushed, such a
// line describes a change that never happened: it is ignored, reported by torn_tail(), and truncated
// before the next append. Any OTHER unparseable line is corruption and makes the constructor throw.
// A failed append (write or flush error) is rolled back to the previous end of file and its id is never
// reused; if that rollback fails, the journal refuses every further append for the rest of its lifetime.
//
// The open journal keeps journal.jsonl open for writing with read-only sharing, so a second writer (another
// vi_tune instance) fails to open it while readers can still inspect the file.
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"

namespace vi {

struct JournalEntry {
  uint64_t id = 0;
  std::string kind;  // selects the restorer (e.g. "settings_file", "power_mode", "process_state")
  std::string key;   // what was changed (path, pid:create_time, ...)
  json::Value before;
  json::Value after;
  uint64_t recorded_unix_ms = 0;
};

struct RestoreResult {
  uint64_t id = 0;
  std::string kind;
  std::string key;
  bool ok = false;
  std::string message;  // empty on success
};

struct TornTail {
  uint64_t offset = 0;  // byte offset of the torn line in journal.jsonl
  uint64_t bytes = 0;   // its length (no terminating '\n')
};

class JournalError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class UndoJournal {
 public:
  // Puts entry.before back. Return an error message on failure.
  using Restorer = std::function<std::expected<void, std::string>(const JournalEntry&)>;

  static constexpr std::string_view kFileName = "journal.jsonl";
  // vi::fs::data_dir() / "journal".
  static std::filesystem::path default_dir();

  // Creates `dir` if needed, opens journal.jsonl and replays it. Throws JournalError when the file cannot be
  // opened (e.g. another writer holds it) or contains a corrupt line other than a torn tail.
  explicit UndoJournal(std::filesystem::path dir = default_dir());
  ~UndoJournal();
  UndoJournal(const UndoJournal&) = delete;
  UndoJournal& operator=(const UndoJournal&) = delete;

  const std::filesystem::path& file() const { return file_; }

  // Appends + flushes a record. Returns its id; on error the caller must NOT apply the change.
  [[nodiscard]] std::expected<uint64_t, std::string> record(std::string_view kind, std::string_view key,
                                                            const json::Value& before, const json::Value& after);
  // Appends + flushes a "restored" marker for a pending id.
  [[nodiscard]] std::expected<void, std::string> mark_restored(uint64_t id);

  // Entries recorded and not yet restored, oldest first. Deep copies: editing them never changes the journal.
  std::vector<JournalEntry> pending() const;
  bool has_pending() const { return !pending_.empty(); }

  void register_restorer(std::string kind, Restorer fn);
  // Restores every pending entry, NEWEST first (undo order). Successful entries are marked restored; entries
  // without a registered restorer, or whose restorer fails or throws, stay pending and report ok = false.
  std::vector<RestoreResult> restore_all();

  // Set when the last line found at open time was torn (see header comment).
  const std::optional<TornTail>& torn_tail() const { return torn_; }

 private:
  std::expected<void, std::string> append_line(const std::string& line);

  std::filesystem::path dir_;
  std::filesystem::path file_;
  void* handle_ = nullptr;  // HANDLE (kept open for the journal's lifetime)
  std::map<uint64_t, JournalEntry> pending_;
  std::map<std::string, Restorer, std::less<>> restorers_;
  uint64_t next_id_ = 1;
  std::optional<TornTail> torn_;
  bool torn_truncated_ = false;
  bool broken_ = false;  // a failed append could not be rolled back: every later append is refused
};

}  // namespace vi
