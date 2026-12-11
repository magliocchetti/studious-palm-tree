// vi_tune recover: UndoJournal::restore_all() with per-entry results (the only way to clear an exit-6 refusal), plus a
// reviewed discard path for an entry that can never be restored (e.g. the game rewrote its settings file and the backup
// is gone). A discard needs the owner to type "discard <id>" at the console after seeing the entry and why its restore
// failed; it is itself journaled (kind "discard_ack", the full original entry kept as its "before"), so the journal file
// remains a complete audit trail. Nothing is ever discarded silently or by a flag alone.
#include <algorithm>
#include <chrono>
#include <format>
#include <map>

#include "commands.h"
#include "vi/core/win.h"

namespace vi::tune::cli {

using json::Value;

namespace {

constexpr std::string_view kDiscardAck = "discard_ack";

// settings_file keys are absolute paths (they can contain the user name): print the file name only.
std::string what_of(const JournalEntry& e) {
  if (e.kind == "settings_file") return vi::to_utf8(std::filesystem::path(vi::to_wide(e.key)).filename().wstring());
  return e.key;
}

std::string when_of(uint64_t unix_ms) {
  const auto t = std::chrono::sys_time<std::chrono::seconds>(std::chrono::seconds(unix_ms / 1000));
  return std::format("{:%Y-%m-%d %H:%M:%S} UTC", t);
}

Value entry_json(const JournalEntry& e) {
  Value o = Value::object();
  o["id"] = e.id;
  o["kind"] = e.kind;
  o["key"] = e.key;
  o["before"] = e.before.clone();
  o["after"] = e.after.clone();
  o["recorded_unix_ms"] = e.recorded_unix_ms;
  return o;
}

// Journals the owner's acknowledgement, then clears the original entry and the acknowledgement. A crash in between
// leaves pending entries that the next `recover` handles: the acknowledgement restores as a no-op (restorer below), the
// original stays pending until it is restored or discarded again.
std::expected<void, std::string> discard(UndoJournal& j, const JournalEntry& e, const std::string& restore_error) {
  Value before = entry_json(e);
  before["restore_error"] = restore_error;
  Value after = Value::object();
  after["action"] = "discarded: the owner acknowledged that this change can never be restored";
  after["confirmation"] = "discard " + std::to_string(e.id);
  auto ack = j.record(kDiscardAck, "entry:" + std::to_string(e.id), before, after);
  if (!ack) return std::unexpected("the acknowledgement could not be journaled (nothing discarded): " + ack.error());
  if (auto r = j.mark_restored(e.id); !r) return std::unexpected("entry " + std::to_string(e.id) + ": " + r.error());
  if (auto r = j.mark_restored(*ack); !r) return std::unexpected("acknowledgement " + std::to_string(*ack) + ": " + r.error());
  return {};
}

}  // namespace

int cmd_recover(Context& ctx, std::span<const std::string> args) {
  auto a = parse_args(args, {{"dry-run"}, {"discard"}, {}, 0, 0});
  if (!a) return report_error(ctx, a.error());
  std::optional<uint64_t> discard_id;
  if (const std::string* d = a->value("discard")) {
    auto id = parse_uint("discard", *d, 1, UINT64_MAX);
    if (!id) return report_error(ctx, id.error());
    discard_id = *id;
  }
  if (discard_id && a->has("dry-run"))
    return report_error(ctx, make_error(ExitCode::usage, "--discard and --dry-run exclude each other"));
  auto env = open_env(ctx, true);
  if (!env) return report_error(ctx, env.error());
  Env& e = **env;
  UndoJournal& j = *e.journal;
  // An acknowledgement left pending by a crash has nothing to put back.
  j.register_restorer(std::string(kDiscardAck), [](const JournalEntry&) -> std::expected<void, std::string> { return {}; });

  const auto pending = j.pending();
  if (pending.empty()) {
    e.out() << "nothing to recover: the undo journal is clean\n";
    return 0;
  }
  e.out() << pending.size() << " pending undo-journal entr" << (pending.size() == 1 ? "y" : "ies") << " (restored newest first):\n";
  for (const JournalEntry& p : pending)
    e.out() << "  #" << p.id << " " << p.kind << " " << what_of(p) << " (recorded " << when_of(p.recorded_unix_ms) << ")\n";
  if (a->has("dry-run")) {
    e.out() << "dry run: nothing restored\n";
    return 0;
  }

  std::map<uint64_t, std::string> failures;
  for (const RestoreResult& r : j.restore_all()) {
    e.out() << "  #" << r.id << " " << r.kind << ": " << (r.ok ? "restored" : "FAILED: " + r.message) << "\n";
    if (!r.ok) failures[r.id] = r.message;
  }

  if (discard_id) {
    const auto still = j.pending();
    const auto it = std::find_if(still.begin(), still.end(), [&](const JournalEntry& p) { return p.id == *discard_id; });
    if (it == still.end()) {
      e.out() << "entry #" << *discard_id << " is not pending (restored, or no such entry): nothing to discard\n";
    } else {
      e.out() << "\nentry #" << it->id << " cannot be restored:\n  kind: " << it->kind << "\n  what: " << what_of(*it)
              << "\n  recorded: " << when_of(it->recorded_unix_ms) << "\n  before: " << it->before.dump(0)
              << "\n  restore error: " << failures[it->id] << "\n"
              << "Discarding gives up on restoring this change for good: the changed state stays on this machine and you "
                 "must fix it by hand if needed. The acknowledgement is journaled.\n";
      const std::string expected = "discard " + std::to_string(it->id);
      const auto answer = ctx.console ? ctx.console->ask("type '" + expected + "' to discard it (anything else keeps it)")
                                      : std::nullopt;
      if (answer && *answer == expected) {
        if (auto d = discard(j, *it, failures[it->id]); !d) return report_error(ctx, make_error(ExitCode::failure, d.error()));
        e.out() << "entry #" << it->id << " discarded (acknowledgement journaled)\n";
      } else {
        e.out() << "entry #" << it->id << " kept\n";
      }
    }
  }

  const auto left = j.pending();
  if (left.empty()) {
    e.out() << "the undo journal is clean\n";
    return 0;
  }
  e.err() << left.size() << " entr" << (left.size() == 1 ? "y" : "ies")
          << " could not be restored: fix the cause (e.g. quit the game) and re-run `vi_tune recover`. An entry that can "
             "never be restored can be discarded after review: `vi_tune recover --discard <id>`\n";
  return static_cast<int>(ExitCode::pending_journal);
}

}  // namespace vi::tune::cli
