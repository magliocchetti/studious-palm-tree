// vi::UndoJournal: pending -> restored survives a reopen, restore order and failure reporting, torn last line,
// corruption and single-writer locking. Every journal lives in a fresh %TEMP% directory.
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"

using vi::JournalEntry;
using vi::UndoJournal;
using vi::json::Value;

namespace {

std::filesystem::path fresh_dir(const wchar_t* name) {
  wchar_t tmp[MAX_PATH + 1] = {};
  GetTempPathW(MAX_PATH + 1, tmp);
  const std::filesystem::path p = std::filesystem::path(tmp) /
                                  (L"vi_test_journal_" + std::to_wstring(GetCurrentProcessId())) / name;
  std::error_code ec;
  std::filesystem::remove_all(p, ec);
  std::filesystem::create_directories(p);
  return p;
}

void append_raw(const std::filesystem::path& file, const std::string& bytes) {
  std::ofstream o(file, std::ios::binary | std::ios::app);
  o.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

uint64_t must(std::expected<uint64_t, std::string> r) {
  if (!r) {
    ::vi::test::report_failure(__FILE__, __LINE__, "record failed: " + r.error());
    throw ::vi::test::Failure{};
  }
  return *r;
}

UndoJournal::Restorer recorder(std::vector<uint64_t>& log) {
  return [&log](const JournalEntry& e) -> std::expected<void, std::string> {
    log.push_back(e.id);
    return {};
  };
}

}  // namespace

VI_TEST(journal_pending_then_restored_survives_reopen) {
  const auto dir = fresh_dir(L"reopen");
  Value before;
  before["render_scale"] = 0.123456789012345;  // must come back bit-exact (round-trip doubles)
  before["list"].push(1);
  Value after = before.clone();
  after["render_scale"] = 0.5;
  uint64_t id1 = 0, id2 = 0;
  {
    UndoJournal j(dir);
    VI_CHECK(!j.has_pending());
    VI_CHECK(!j.torn_tail().has_value());
    id1 = must(j.record("settings_file", "a.json", before, after));
    id2 = must(j.record("power_mode", "ac", Value(1), Value(2)));
    VI_CHECK(id2 > id1);
    VI_CHECK_EQ(j.pending().size(), size_t{2});
    VI_CHECK(j.mark_restored(id1).has_value());
    VI_CHECK(!j.mark_restored(id1).has_value());  // no longer pending
    VI_CHECK_EQ(j.pending().size(), size_t{1});
  }
  {
    UndoJournal j(dir);
    const auto p = j.pending();
    VI_REQUIRE(p.size() == 1);
    VI_CHECK_EQ(p[0].id, id2);
    VI_CHECK_EQ(p[0].kind, std::string("power_mode"));
    VI_CHECK_EQ(p[0].key, std::string("ac"));
    VI_CHECK(p[0].before == Value(1) && p[0].after == Value(2));
    VI_CHECK(p[0].recorded_unix_ms > 0);
    const uint64_t id3 = must(j.record("settings_file", "a.json", before, after));
    VI_CHECK(id3 > id2);  // ids keep increasing across reopen
    std::vector<uint64_t> log;
    j.register_restorer("power_mode", recorder(log));
    j.register_restorer("settings_file", [&](const JournalEntry& e) -> std::expected<void, std::string> {
      log.push_back(e.id);
      VI_CHECK(e.before == before);  // deep-equal, doubles bit-exact
      VI_CHECK(e.before.find("render_scale")->as_double() == 0.123456789012345);
      return {};
    });
    const auto results = j.restore_all();
    VI_REQUIRE(results.size() == 2);
    VI_CHECK(results[0].ok && results[1].ok);
    VI_CHECK(log == (std::vector<uint64_t>{id3, id2}));  // newest first
    VI_CHECK(!j.has_pending());
  }
  {
    UndoJournal j(dir);
    VI_CHECK(!j.has_pending());
  }
}

VI_TEST(journal_record_copies_its_inputs) {
  const auto dir = fresh_dir(L"copies");
  UndoJournal j(dir);
  Value before;
  before["k"] = 1;
  must(j.record("x", "k", before, Value()));
  before["k"] = 99;  // the caller keeps editing its document
  VI_CHECK(j.pending()[0].before.find("k")->as_int64() == 1);
  // pending() hands out deep copies: editing one must not change what the journal will restore.
  auto snapshot = j.pending();
  snapshot[0].before["k"] = 42;
  VI_CHECK(j.pending()[0].before.find("k")->as_int64() == 1);
  VI_CHECK(!j.record("", "k", Value(), Value()).has_value());  // a kind is required
}

VI_TEST(journal_restore_failures_stay_pending) {
  const auto dir = fresh_dir(L"failures");
  UndoJournal j(dir);
  const uint64_t a = must(j.record("no_restorer", "a", Value(), Value()));
  const uint64_t b = must(j.record("fails", "b", Value(), Value()));
  const uint64_t c = must(j.record("throws", "c", Value(), Value()));
  const uint64_t d = must(j.record("works", "d", Value(), Value()));
  std::vector<uint64_t> log;
  j.register_restorer("fails", [](const JournalEntry&) -> std::expected<void, std::string> {
    return std::unexpected(std::string("access denied"));
  });
  j.register_restorer("throws", [](const JournalEntry&) -> std::expected<void, std::string> {
    throw std::runtime_error("boom");
  });
  j.register_restorer("works", recorder(log));
  const auto r = j.restore_all();
  VI_REQUIRE(r.size() == 4);
  VI_CHECK(r[0].id == d && r[0].ok);
  VI_CHECK(r[1].id == c && !r[1].ok && r[1].message.find("boom") != std::string::npos);
  VI_CHECK(r[2].id == b && !r[2].ok && r[2].message == "access denied");
  VI_CHECK(r[3].id == a && !r[3].ok && r[3].message.find("no restorer") != std::string::npos);
  const auto p = j.pending();
  VI_REQUIRE(p.size() == 3);
  VI_CHECK(p[0].id == a && p[1].id == b && p[2].id == c);
}

// A crash inside record() leaves a last line without '\n'. That record never returned, so its change was never
// applied: the line is reported as torn, is NOT restored, and is truncated before the next append.
VI_TEST(journal_torn_last_line_is_reported_and_not_restored) {
  const auto dir = fresh_dir(L"torn");
  uint64_t id1 = 0, id2 = 0;
  std::filesystem::path file;
  {
    UndoJournal j(dir);
    id1 = must(j.record("k", "one", Value(1), Value(2)));
    id2 = must(j.record("k", "two", Value(3), Value(4)));
    file = j.file();
  }
  const uint64_t good_size = std::filesystem::file_size(file);
  const std::string torn = R"({"v":1,"op":"record","id":3,"kind":"k","key":"torn-three","bef)";
  append_raw(file, torn);
  std::vector<uint64_t> log;
  {
    UndoJournal j(dir);
    VI_REQUIRE(j.torn_tail().has_value());
    VI_CHECK_EQ(j.torn_tail()->offset, good_size);
    VI_CHECK_EQ(j.torn_tail()->bytes, static_cast<uint64_t>(torn.size()));
    const auto p = j.pending();
    VI_REQUIRE(p.size() == 2);
    VI_CHECK(p[0].id == id1 && p[1].id == id2);
    j.register_restorer("k", recorder(log));
    const auto r = j.restore_all();
    VI_CHECK_EQ(r.size(), size_t{2});
    VI_CHECK(log == (std::vector<uint64_t>{id2, id1}));  // the torn record (id 3) is never restored
  }
  // The appends above truncated the torn bytes first: every line now parses and ends with '\n'.
  auto text = vi::fs::read_file(file);
  VI_REQUIRE(text.has_value());
  VI_CHECK(!text->empty() && text->back() == '\n');
  VI_CHECK(text->find("torn-three") == std::string::npos);
  size_t pos = 0;
  while (pos < text->size()) {
    const size_t nl = text->find('\n', pos);
    VI_CHECK(vi::json::parse(std::string_view(*text).substr(pos, nl - pos)).has_value());
    pos = nl + 1;
  }
  UndoJournal again(dir);
  VI_CHECK(!again.torn_tail().has_value());
  VI_CHECK(!again.has_pending());
}

VI_TEST(journal_corrupt_middle_line_is_an_error) {
  const auto dir = fresh_dir(L"corrupt");
  std::filesystem::path file;
  {
    UndoJournal j(dir);
    must(j.record("k", "one", Value(), Value()));
    file = j.file();
  }
  append_raw(file, "this is not json\n");
  bool threw = false;
  try {
    UndoJournal j(dir);
  } catch (const vi::JournalError& e) {
    threw = std::string(e.what()).find("corrupt line 2") != std::string::npos;
  }
  VI_CHECK(threw);
}

VI_TEST(journal_single_writer) {
  const auto dir = fresh_dir(L"locked");
  UndoJournal first(dir);
  bool threw = false;
  try {
    UndoJournal second(dir);
  } catch (const vi::JournalError&) {
    threw = true;
  }
  VI_CHECK(threw);
  // Readers can still inspect the file while the writer holds it.
  VI_CHECK(vi::fs::read_file(first.file()).has_value());
}

// A failed append must leave the journal consistent: record() reports the error, its id is never reused, later
// records still work, and the file reopens without a corrupt or duplicate line. The failure is forced for real:
// a second handle holds an exclusive byte-range lock from the current end of file onward, so the journal's
// WriteFile there fails with ERROR_LOCK_VIOLATION (LockFileEx: locking past EOF is allowed and also blocks
// other handles of the same process).
VI_TEST(journal_failed_append_is_rolled_back_and_id_not_reused) {
  const auto dir = fresh_dir(L"failed_append");
  uint64_t id1 = 0, id3 = 0;
  {
    UndoJournal j(dir);
    id1 = must(j.record("k", "one", Value(1), Value(2)));
    const uint64_t size_before = std::filesystem::file_size(j.file());
    {
      HANDLE other = CreateFileW(j.file().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      VI_REQUIRE(other != INVALID_HANDLE_VALUE);
      OVERLAPPED at{};
      at.Offset = static_cast<DWORD>(size_before);
      at.OffsetHigh = static_cast<DWORD>(size_before >> 32);
      const BOOL locked = LockFileEx(other, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1u << 20, 0, &at);
      if (!locked) CloseHandle(other);
      VI_REQUIRE(locked);
      const auto blocked = j.record("k", "blocked", Value(3), Value(4));
      VI_CHECK(!blocked.has_value());
      VI_CHECK_EQ(std::filesystem::file_size(j.file()), size_before);  // nothing left behind
      VI_CHECK_EQ(j.pending().size(), size_t{1});
      UnlockFileEx(other, 0, 1u << 20, 0, &at);
      CloseHandle(other);
    }
    id3 = must(j.record("k", "three", Value(5), Value(6)));
    VI_CHECK(id3 > id1 + 1);  // the failed record's id was consumed, never reused
    VI_CHECK_EQ(j.pending().size(), size_t{2});
  }
  UndoJournal again(dir);  // must not throw (no corrupt line, no duplicate id)
  VI_CHECK(!again.torn_tail().has_value());
  const auto p = again.pending();
  VI_REQUIRE(p.size() == 2);
  VI_CHECK(p[0].id == id1 && p[1].id == id3);
  VI_CHECK_EQ(p[1].key, std::string("three"));
}

VI_TEST(journal_default_dir_follows_data_dir) {
  // CTest sets VI_NATIVE_DATA_DIR for this test (vi_add_test ENVIRONMENT); never the real LocalAppData.
  wchar_t buf[MAX_PATH + 1] = {};
  if (GetEnvironmentVariableW(vi::fs::kDataDirEnv, buf, MAX_PATH + 1) == 0)
    VI_SKIP("VI_NATIVE_DATA_DIR not set by the runner (exe started outside CTest)");
  VI_CHECK(UndoJournal::default_dir() == std::filesystem::path(buf) / L"journal");
}

VI_TEST(journal_zz_cleanup) {
  wchar_t tmp[MAX_PATH + 1] = {};
  GetTempPathW(MAX_PATH + 1, tmp);
  std::error_code ec;
  std::filesystem::remove_all(std::filesystem::path(tmp) / (L"vi_test_journal_" + std::to_wstring(GetCurrentProcessId())),
                              ec);
  VI_CHECK(!ec);
}
