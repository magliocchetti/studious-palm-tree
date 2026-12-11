// vi::fs: data_dir override, atomic_write (create / replace / failure cleanup), read_file limits,
// the OneDrive heuristic. Every path lives under a fresh directory in %TEMP%; VI_DATA_DIR always
// points there, so no test reads or writes the real per-user data directory.
#include <windows.h>

#include <cstddef>
#include <cwctype>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "vi/core/fs.h"
#include "vi/core/test.h"

namespace {

std::filesystem::path temp_root() {
  static const std::filesystem::path root = [] {
    wchar_t tmp[MAX_PATH + 1] = {};
    GetTempPathW(MAX_PATH + 1, tmp);
    std::filesystem::path p = std::filesystem::path(tmp) / (L"vi_test_fs_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(p, ec);
    std::filesystem::create_directories(p);
    return p;
  }();
  return root;
}

std::optional<std::wstring> get_env(const wchar_t* name) {
  wchar_t buf[32768];
  const DWORD n = GetEnvironmentVariableW(name, buf, 32768);
  if (n == 0 || n >= 32768) return std::nullopt;
  return std::wstring(buf, n);
}

// Sets (or clears, for nullopt) an environment variable for the scope, then restores the previous value.
class ScopedEnv {
 public:
  ScopedEnv(const wchar_t* name, std::optional<std::wstring> value) : name_(name), old_(get_env(name)) {
    SetEnvironmentVariableW(name, value ? value->c_str() : nullptr);
  }
  ~ScopedEnv() { SetEnvironmentVariableW(name_, old_ ? old_->c_str() : nullptr); }
  ScopedEnv(const ScopedEnv&) = delete;
  ScopedEnv& operator=(const ScopedEnv&) = delete;

 private:
  const wchar_t* name_;
  std::optional<std::wstring> old_;
};

// By value: dereferencing read_file()'s result inside VI_CHECK_EQ would bind a reference into a destroyed
// temporary std::expected.
std::string content(const std::filesystem::path& f, size_t max_bytes = size_t{64} << 20) {
  auto r = vi::fs::read_file(f, max_bytes);
  if (!r) {
    ::vi::test::report_failure(__FILE__, __LINE__, "read_file failed: " + r.error().message);
    return "<read failed>";
  }
  return std::move(*r);
}

size_t count_tmp_files(const std::filesystem::path& dir) {
  size_t n = 0;
  for (const auto& e : std::filesystem::directory_iterator(dir))
    if (e.path().extension() == L".tmp") ++n;
  return n;
}

}  // namespace

// vi_add_test(... ENVIRONMENT VI_DATA_DIR=<build dir>) sets the variable for the whole run; when it
// is present (always under CTest) data_dir() must return it verbatim.
VI_TEST(fs_data_dir_honours_ctest_environment) {
  const auto env = get_env(vi::fs::kDataDirEnv);
  if (!env) VI_SKIP("VI_DATA_DIR not set by the runner (exe started outside CTest)");
  VI_CHECK(vi::fs::data_dir() == std::filesystem::path(*env));
}

VI_TEST(fs_data_dir_override_and_default) {
  const std::filesystem::path mine = temp_root() / L"data";
  {
    ScopedEnv e(vi::fs::kDataDirEnv, mine.wstring());
    VI_CHECK(vi::fs::data_dir() == mine);
  }
  {
    // Without the override: <LocalAppData>/studious-palm-tree. Only the path is computed; nothing is created.
    ScopedEnv e(vi::fs::kDataDirEnv, std::nullopt);
    auto local = vi::fs::known_folder(vi::fs::KnownFolder::LocalAppData);
    VI_REQUIRE(local.has_value());
    VI_CHECK(vi::fs::data_dir() == *local / L"studious-palm-tree");
  }
  {
    ScopedEnv e(vi::fs::kDataDirEnv, std::wstring());  // empty counts as unset
    VI_CHECK(vi::fs::data_dir().filename() == L"studious-palm-tree");
  }
  auto docs = vi::fs::known_folder(vi::fs::KnownFolder::Documents);
  VI_REQUIRE(docs.has_value());
  VI_CHECK(docs->is_absolute());
}

VI_TEST(fs_atomic_write_creates_and_replaces_without_leftovers) {
  const std::filesystem::path dir = temp_root() / L"atomic";
  std::filesystem::create_directories(dir);
  const std::filesystem::path f = dir / L"settings.json";

  auto r = vi::fs::atomic_write(f, std::string_view("{\"v\":1}"));
  VI_REQUIRE(r.has_value());
  VI_CHECK_EQ(content(f), std::string("{\"v\":1}"));
  VI_CHECK_EQ(count_tmp_files(dir), size_t{0});

  const std::string bin("a\0b\r\n\xff longer replacement", 26);
  r = vi::fs::atomic_write(f, bin);
  VI_REQUIRE(r.has_value());
  VI_CHECK_EQ(content(f), bin);
  VI_CHECK_EQ(count_tmp_files(dir), size_t{0});
  size_t entries = 0;
  for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(dir)) ++entries;
  VI_CHECK_EQ(entries, size_t{1});

  // Shrinking replacement and an empty file.
  VI_REQUIRE(vi::fs::atomic_write(f, std::string_view("x")).has_value());
  VI_CHECK_EQ(content(f), std::string("x"));
  VI_REQUIRE(vi::fs::atomic_write(f, std::string_view("")).has_value());
  VI_CHECK_EQ(content(f), std::string());
  VI_CHECK_EQ(count_tmp_files(dir), size_t{0});
}

VI_TEST(fs_atomic_write_failures_clean_up) {
  const std::filesystem::path dir = temp_root() / L"atomic_fail";
  std::filesystem::create_directories(dir / L"subdir");
  auto r = vi::fs::atomic_write(dir / L"subdir", std::string_view("x"));  // target is a directory
  VI_CHECK(!r.has_value());
  r = vi::fs::atomic_write(dir / L"no_such_dir" / L"f.txt", std::string_view("x"));  // parent missing
  VI_CHECK(!r.has_value());
  if (!r) VI_CHECK_EQ(r.error().win32, static_cast<uint32_t>(ERROR_PATH_NOT_FOUND));
  VI_CHECK_EQ(count_tmp_files(dir), size_t{0});
}

// Another handle without FILE_SHARE_DELETE (what an on-access scanner or an indexer holds for a moment) makes
// ReplaceFileW fail with one of the two errors atomic_write retries (ERROR_SHARING_VIOLATION for this holder;
// ERROR_UNABLE_TO_REMOVE_REPLACED was seen from Defender). atomic_write retries until the holder lets go, and gives
// up with that error, the old content and no temporary file when it never does.
VI_TEST(fs_atomic_write_waits_for_a_transient_holder) {
  const std::filesystem::path dir = temp_root() / L"atomic_held";
  std::filesystem::create_directories(dir);
  const std::filesystem::path f = dir / L"settings.json";
  VI_REQUIRE(vi::fs::atomic_write(f, std::string_view("old")).has_value());
  auto hold = [&] {
    return CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                       nullptr);
  };

  // Precondition on this OS: while the handle is open a plain ReplaceFileW fails with an error atomic_write retries.
  HANDLE h = hold();
  VI_REQUIRE(h != INVALID_HANDLE_VALUE);
  const std::filesystem::path probe = dir / L"probe.tmp";
  VI_REQUIRE(vi::fs::atomic_write(probe, std::string_view("probe")).has_value());
  const BOOL replaced = ReplaceFileW(f.c_str(), probe.c_str(), nullptr, 0, nullptr, nullptr);
  const DWORD probe_error = GetLastError();
  VI_REQUIRE(!replaced);
  VI_REQUIRE(probe_error == ERROR_SHARING_VIOLATION || probe_error == ERROR_UNABLE_TO_REMOVE_REPLACED);
  VI_REQUIRE(DeleteFileW(probe.c_str()));

  // A holder that lets go once atomic_write has staged its temporary file (so the first replace meets the handle).
  std::thread closer([&] {
    for (int waited_ms = 0; count_tmp_files(dir) == 0 && waited_ms < 5000; ++waited_ms) Sleep(1);
    Sleep(100);
    CloseHandle(h);
  });
  auto r = vi::fs::atomic_write(f, std::string_view("new"));
  closer.join();
  VI_REQUIRE(r.has_value());
  VI_CHECK_EQ(content(f), std::string("new"));
  VI_CHECK_EQ(count_tmp_files(dir), size_t{0});

  // A holder that never lets go: the error comes back, the target is unchanged, the temporary file is gone.
  h = hold();
  VI_REQUIRE(h != INVALID_HANDLE_VALUE);
  r = vi::fs::atomic_write(f, std::string_view("never"));
  CloseHandle(h);
  VI_REQUIRE(!r.has_value());
  VI_CHECK_EQ(r.error().win32, static_cast<uint32_t>(probe_error));
  VI_CHECK_EQ(content(f), std::string("new"));
  VI_CHECK_EQ(count_tmp_files(dir), size_t{0});
}

VI_TEST(fs_read_file_limits) {
  const std::filesystem::path dir = temp_root() / L"read";
  std::filesystem::create_directories(dir);
  const std::filesystem::path f = dir / L"ten.bin";
  VI_REQUIRE(vi::fs::atomic_write(f, std::string_view("0123456789")).has_value());
  VI_CHECK_EQ(content(f, 10), std::string("0123456789"));
  auto big = vi::fs::read_file(f, 5);
  VI_CHECK(!big.has_value());
  if (!big) VI_CHECK_EQ(big.error().win32, static_cast<uint32_t>(ERROR_FILE_TOO_LARGE));
  auto missing = vi::fs::read_file(dir / L"missing.bin");
  VI_CHECK(!missing.has_value());
  if (!missing) VI_CHECK_EQ(missing.error().win32, static_cast<uint32_t>(ERROR_FILE_NOT_FOUND));
}

VI_TEST(fs_is_under_onedrive_heuristic) {
  const std::filesystem::path root = temp_root() / L"OneDriveRoot";
  ScopedEnv a(L"OneDrive", root.wstring());
  ScopedEnv b(L"OneDriveConsumer", std::nullopt);
  ScopedEnv c(L"OneDriveCommercial", std::nullopt);
  VI_CHECK(vi::fs::is_under_onedrive(root));
  VI_CHECK(vi::fs::is_under_onedrive(root / L"Documents" / L"Game" / L"settings.xml"));
  // Case-insensitive, normalised (.. and trailing separators).
  std::wstring upper = root.wstring();
  for (wchar_t& ch : upper) ch = static_cast<wchar_t>(towupper(ch));
  VI_CHECK(vi::fs::is_under_onedrive(std::filesystem::path(upper) / L"x"));
  VI_CHECK(vi::fs::is_under_onedrive(root / L"a" / L".." / L"b"));
  // Component-wise: a sibling sharing the textual prefix is NOT under the root.
  VI_CHECK(!vi::fs::is_under_onedrive(temp_root() / L"OneDriveRootX" / L"f.txt"));
  VI_CHECK(!vi::fs::is_under_onedrive(temp_root()));
  VI_CHECK(!vi::fs::is_under_onedrive(root / L".." / L"elsewhere"));
  {
    ScopedEnv commercial(L"OneDriveCommercial", (temp_root() / L"Work").wstring());
    VI_CHECK(vi::fs::is_under_onedrive(temp_root() / L"Work" / L"doc.txt"));
  }
  ScopedEnv none(L"OneDrive", std::nullopt);
  VI_CHECK(!vi::fs::is_under_onedrive(root / L"Documents"));
}

VI_TEST(fs_zz_cleanup) {
  std::error_code ec;
  std::filesystem::remove_all(temp_root(), ec);
  VI_CHECK(!ec);
}
