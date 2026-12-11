#include "vi/core/undo_journal.h"

#include <windows.h>

#include <algorithm>
#include <exception>
#include <string>
#include <system_error>
#include <utility>

#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/win.h"

namespace vi {
namespace {

constexpr int64_t kFormatVersion = 1;
constexpr size_t kReadChunkBytes = size_t{1} << 24;  // 16 MiB: ReadFile takes a DWORD length, so read in chunks

uint64_t unix_ms_now() {
  FILETIME ft{};
  GetSystemTimeAsFileTime(&ft);
  const uint64_t t100ns = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
  constexpr uint64_t kEpochDelta100ns = 116444736000000000ULL;  // 1601-01-01 -> 1970-01-01 in 100 ns units
  return t100ns >= kEpochDelta100ns ? (t100ns - kEpochDelta100ns) / 10000 : 0;
}

std::string serialize(const json::Value& v) {
  json::DumpOptions opt;
  opt.indent = 0;
  opt.round_trip_doubles = true;
  return v.dump(opt);
}

HANDLE h(void* p) { return static_cast<HANDLE>(p); }

}  // namespace

std::filesystem::path UndoJournal::default_dir() { return fs::data_dir() / L"journal"; }

UndoJournal::UndoJournal(std::filesystem::path dir) : dir_(std::move(dir)) {
  std::error_code ec;
  std::filesystem::create_directories(dir_, ec);
  if (ec) throw JournalError("undo journal: cannot create " + to_utf8(dir_.wstring()) + ": " + ec.message());
  file_ = dir_ / kFileName;
  // Owned locally until replay succeeds: a throwing constructor never runs the destructor.
  UniqueHandle file(CreateFileW(file_.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!file) {
    const DWORD e = GetLastError();
    throw JournalError("undo journal: cannot open " + to_utf8(file_.wstring()) + " (" + win32_error_string(e) +
                       (e == ERROR_SHARING_VIOLATION ? "; another writer holds the journal" : "") + ")");
  }
  HANDLE f = file.get();

  // Replay.
  std::string text;
  {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f, &size)) throw JournalError("undo journal: size: " + win32_error_string(GetLastError()));
    text.resize(static_cast<size_t>(size.QuadPart));
    size_t off = 0;
    while (off < text.size()) {
      DWORD got = 0;
      if (!ReadFile(f, text.data() + off, static_cast<DWORD>(std::min<size_t>(text.size() - off, kReadChunkBytes)),
                    &got, nullptr))
        throw JournalError("undo journal: read: " + win32_error_string(GetLastError()));
      if (got == 0) break;
      off += got;
    }
    text.resize(off);
  }
  size_t pos = 0;
  size_t line_no = 0;
  while (pos < text.size()) {
    const size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) {
      torn_ = TornTail{pos, text.size() - pos};
      break;
    }
    ++line_no;
    const std::string_view line(text.data() + pos, nl - pos);
    const size_t line_off = pos;
    pos = nl + 1;
    if (line.empty()) continue;
    const auto bad = [&](const std::string& why) {
      return JournalError("undo journal: corrupt line " + std::to_string(line_no) + " at byte " +
                          std::to_string(line_off) + " of " + to_utf8(file_.wstring()) + ": " + why);
    };
    auto v = json::parse(line);
    if (!v) throw bad(json::to_string(v.error()));
    const json::Value* op = v->find("op");
    const json::Value* idv = v->find("id");
    const std::string* ops = op ? op->as_string() : nullptr;
    const auto id = idv ? idv->as_uint64() : std::nullopt;
    if (!ops || !id || *id == 0) throw bad("missing op/id");
    if (*ops == "record") {
      JournalEntry e;
      e.id = *id;
      const json::Value* kind = v->find("kind");
      const json::Value* key = v->find("key");
      if (!kind || !kind->as_string() || !key || !key->as_string()) throw bad("record without kind/key");
      e.kind = *kind->as_string();
      e.key = *key->as_string();
      if (const json::Value* b = v->find("before")) e.before = *b;
      if (const json::Value* a = v->find("after")) e.after = *a;
      if (const json::Value* t = v->find("unix_ms"))
        if (const auto ms = t->as_uint64()) e.recorded_unix_ms = *ms;
      if (pending_.contains(e.id)) throw bad("duplicate record id " + std::to_string(e.id));
      pending_.emplace(e.id, std::move(e));
    } else if (*ops == "restored") {
      pending_.erase(*id);  // restoring an unknown id is harmless (already gone)
    } else {
      throw bad("unknown op '" + *ops + "'");
    }
    if (*id >= next_id_) next_id_ = *id + 1;
  }
  handle_ = file.release();
}

UndoJournal::~UndoJournal() {
  if (handle_) CloseHandle(h(handle_));
}

std::expected<void, std::string> UndoJournal::append_line(const std::string& line) {
  HANDLE f = h(handle_);
  if (torn_ && !torn_truncated_) {
    // Drop the torn tail so the next record does not get glued onto it.
    LARGE_INTEGER at{};
    at.QuadPart = static_cast<LONGLONG>(torn_->offset);
    if (!SetFilePointerEx(f, at, nullptr, FILE_BEGIN) || !SetEndOfFile(f) || !FlushFileBuffers(f))
      return std::unexpected("undo journal: truncating the torn tail failed: " + win32_error_string(GetLastError()));
    torn_truncated_ = true;
  }
  if (broken_)
    return std::unexpected(std::string("undo journal: disabled: an earlier failed append could not be rolled back"));
  LARGE_INTEGER zero{}, end{};
  if (!SetFilePointerEx(f, zero, &end, FILE_END))
    return std::unexpected("undo journal: seek: " + win32_error_string(GetLastError()));
  const std::string data = line + "\n";
  if (data.size() > MAXDWORD) return std::unexpected(std::string("undo journal: record larger than 4 GiB"));
  DWORD wrote = 0;
  const bool written = WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &wrote, nullptr) && wrote == data.size();
  const DWORD write_err = written ? 0 : GetLastError();
  if (written && FlushFileBuffers(f)) return {};
  const DWORD err = written ? GetLastError() : write_err;
  // Roll back whatever reached the file (a partial line, or a whole line whose flush failed). Left in place it
  // would be glued to the next append, or repeat an id, and every later open would throw on a "corrupt" middle
  // line, blocking all pending restores. If the rollback itself fails, refuse further appends: callers then
  // never apply a change, and a partial last line is a torn tail at the next open.
  LARGE_INTEGER now{};
  if (!GetFileSizeEx(f, &now) || now.QuadPart != end.QuadPart) {
    if (SetFilePointerEx(f, end, nullptr, FILE_BEGIN) && SetEndOfFile(f))
      FlushFileBuffers(f);
    else
      broken_ = true;
  }
  return std::unexpected(std::string(written ? "undo journal: flush: " : "undo journal: write: ") +
                         win32_error_string(err));
}

std::expected<uint64_t, std::string> UndoJournal::record(std::string_view kind, std::string_view key,
                                                         const json::Value& before, const json::Value& after) {
  if (kind.empty()) return std::unexpected(std::string("undo journal: empty kind"));
  JournalEntry e;
  // The id is consumed even if the append fails, so a line that did reach the disk can never share its id
  // with a later record (replay rejects duplicate ids).
  e.id = next_id_++;
  e.kind = std::string(kind);
  e.key = std::string(key);
  e.before = before.clone();  // the journal's copy must not alias the caller's (mutable) documents
  e.after = after.clone();
  e.recorded_unix_ms = unix_ms_now();
  json::Value line;
  line["v"] = kFormatVersion;
  line["op"] = "record";
  line["id"] = e.id;
  line["kind"] = e.kind;
  line["key"] = e.key;
  line["before"] = e.before;
  line["after"] = e.after;
  line["unix_ms"] = e.recorded_unix_ms;
  if (auto r = append_line(serialize(line)); !r) return std::unexpected(r.error());
  const uint64_t id = e.id;
  pending_.emplace(id, std::move(e));
  return id;
}

std::expected<void, std::string> UndoJournal::mark_restored(uint64_t id) {
  if (!pending_.contains(id)) return std::unexpected("undo journal: id " + std::to_string(id) + " is not pending");
  json::Value line;
  line["v"] = kFormatVersion;
  line["op"] = "restored";
  line["id"] = id;
  line["unix_ms"] = unix_ms_now();
  if (auto r = append_line(serialize(line)); !r) return r;
  pending_.erase(id);
  return {};
}

std::vector<JournalEntry> UndoJournal::pending() const {
  std::vector<JournalEntry> out;
  out.reserve(pending_.size());
  for (const auto& [id, e] : pending_) {
    // Deep copies: a plain JournalEntry copy would share before/after containers with the journal's own state
    // (json.h aliasing warning), so a caller editing the result would silently change what restore_all() puts back.
    JournalEntry c = e;
    c.before = e.before.clone();
    c.after = e.after.clone();
    out.push_back(std::move(c));
  }
  return out;
}

void UndoJournal::register_restorer(std::string kind, Restorer fn) { restorers_[std::move(kind)] = std::move(fn); }

std::vector<RestoreResult> UndoJournal::restore_all() {
  std::vector<RestoreResult> results;
  const std::vector<JournalEntry> todo = pending();
  for (auto it = todo.rbegin(); it != todo.rend(); ++it) {
    const JournalEntry& e = *it;
    RestoreResult r{e.id, e.kind, e.key, false, {}};
    const auto fn = restorers_.find(e.kind);
    if (fn == restorers_.end() || !fn->second) {
      r.message = "no restorer registered for kind '" + e.kind + "'";
    } else {
      try {
        if (auto ok = fn->second(e); !ok) {
          r.message = ok.error().empty() ? "restorer failed" : ok.error();
        } else if (auto m = mark_restored(e.id); !m) {
          r.message = "restored, but marking it failed: " + m.error();
        } else {
          r.ok = true;
        }
      } catch (const std::exception& ex) {
        r.message = std::string("restorer threw: ") + ex.what();
      } catch (...) {
        r.message = "restorer threw a non-standard exception";
      }
    }
    results.push_back(std::move(r));
  }
  return results;
}

}  // namespace vi
