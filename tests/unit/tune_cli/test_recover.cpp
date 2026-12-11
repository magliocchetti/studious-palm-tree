// vi_tune recover: an injected pending settings entry (a crash after the write) is restored and a second recover is a
// no-op; an entry that can never be restored stays pending (exit 6) until the owner reviews it and types the exact
// confirmation, and the discard itself is journaled.
#include "cli_test_util.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"

using namespace vi;
using namespace vi::tune::cli_test;

namespace {

// Journals a settings_file change exactly as vi::tune::SettingsTxn does (journal, backup, write), then "crashes".
uint64_t inject(const std::filesystem::path& file, const std::string& original, const std::string& changed,
                bool keep_backup) {
  write_text(file, original);
  const std::string sha = vi::sha256_hex(original);
  const auto backup = data_dir() / "tune" / "backups" / (sha + ".bak");
  json::Value before = json::Value::object();
  before["existed"] = true;
  before["sha256"] = sha;
  before["size"] = static_cast<uint64_t>(original.size());
  before["backup"] = vi::to_utf8(backup.generic_wstring());
  json::Value after = json::Value::object();
  after["sha256"] = vi::sha256_hex(changed);
  after["write"] = true;
  after["role"] = "primary";
  after["game"] = "refrender";
  UndoJournal j(data_dir() / "journal");
  auto id = j.record("settings_file", vi::to_utf8(file.generic_wstring()), before, after);
  if (!id) throw std::runtime_error("journal record failed");
  if (keep_backup) write_text(backup, original);
  write_text(file, changed);
  return *id;
}

bool journal_clean() {
  UndoJournal j(data_dir() / "journal");
  return !j.has_pending();
}

}  // namespace

VI_TEST(recover_restores_then_is_a_no_op) {
  (void)fresh_dir("journal");
  (void)fresh_dir("tune");
  const auto file = fresh_dir("game_a") / "settings.json";
  const std::string original = "{\n  \"render_scale\": 1.0\n}\n";
  inject(file, original, "{\n  \"render_scale\": 0.5\n}\n", true);

  const Result dry = run_vi_tune({"recover", "--dry-run"});
  VI_CHECK_EQ(dry.exit_code, 0);
  VI_CHECK(dry.out.find("settings_file settings.json") != std::string::npos);
  VI_CHECK(read_text(file) != original);  // a dry run restores nothing
  VI_CHECK(!journal_clean());

  const Result r = run_vi_tune({"recover"});
  VI_CHECK_EQ(r.exit_code, 0);
  VI_CHECK(r.out.find("restored") != std::string::npos);
  VI_CHECK(read_text(file) == original);
  VI_CHECK(journal_clean());

  const Result again = run_vi_tune({"recover"});
  VI_CHECK_EQ(again.exit_code, 0);
  VI_CHECK(again.out.find("nothing to recover") != std::string::npos);
  VI_CHECK(read_text(file) == original);
}

VI_TEST(recover_discard_needs_review_and_is_journaled) {
  (void)fresh_dir("journal");
  (void)fresh_dir("tune");
  const auto file = fresh_dir("game_b") / "settings.json";
  const std::string changed = "{\n  \"render_scale\": 0.25\n}\n";
  const uint64_t id = inject(file, "{\n  \"render_scale\": 1.0\n}\n", changed, false);  // the backup is gone
  const std::string ids = std::to_string(id);

  const Result fail = run_vi_tune({"recover"});
  VI_CHECK_EQ(fail.exit_code, 6);
  VI_CHECK(fail.out.find("FAILED") != std::string::npos);
  VI_CHECK(!journal_clean());

  // Declined, wrong text, or no input at all: the entry is kept.
  VI_CHECK_EQ(run_vi_tune({"recover", "--discard", ids}, "no\n").exit_code, 6);
  VI_CHECK_EQ(run_vi_tune({"recover", "--discard", ids}, "discard " + std::to_string(id + 1) + "\n").exit_code, 6);
  VI_CHECK_EQ(run_vi_tune({"recover", "--discard", ids}).exit_code, 6);
  VI_CHECK(!journal_clean());
  VI_CHECK_EQ(run_vi_tune({"recover", "--discard", ids, "--dry-run"}).exit_code, 2);

  const Result ok = run_vi_tune({"recover", "--discard", ids}, "discard " + ids + "\n");
  VI_CHECK_EQ(ok.exit_code, 0);
  VI_CHECK(ok.out.find("discarded") != std::string::npos);
  VI_CHECK(journal_clean());
  VI_CHECK(read_text(file) == changed);  // discarding changes nothing on disk
  const std::string log = read_text(data_dir() / "journal" / std::string(UndoJournal::kFileName));
  VI_CHECK(log.find("\"discard_ack\"") != std::string::npos);
  VI_CHECK(log.find("entry:" + ids) != std::string::npos);
  VI_CHECK(run_vi_tune({"recover"}).out.find("nothing to recover") != std::string::npos);
}
