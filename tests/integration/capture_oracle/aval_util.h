#pragma once
// Shared helpers of the a_validation integration tests (docs/PHASE1_DESIGN.md "a_validation"): per-test data
// directories, launching the in-tree programs, and reading the renderer's in-process ground truth.
#include <windows.h>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "vi/core/csv.h"
#include "vi/core/fs.h"
#include "vi/core/json.h"
#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/core/win.h"
#include "vi/procctl/launch.h"

namespace vi::aval {

[[noreturn]] inline void fail(const std::string& msg, std::source_location at = std::source_location::current()) {
  vi::test::report_failure(at.file_name(), static_cast<int>(at.line()), msg);
  throw vi::test::Failure{};
}

inline std::filesystem::path exe_dir() {
  std::wstring buf(MAX_PATH, L'\0');
  while (true) {
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) fail("GetModuleFileNameW: " + vi::win32_error_string(GetLastError()));
    if (n < buf.size()) return std::filesystem::path(buf.substr(0, n)).parent_path();
    buf.resize(buf.size() * 2);
  }
}

// A logged-on, unlocked session: windowed runs need it.
inline bool interactive_desktop() {
  HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (!d) return false;
  CloseDesktop(d);
  return true;
}

// <base>/<test>, emptied, then exported as VI_NATIVE_DATA_DIR so this process and every child (refrender, vi_tune)
// keep settings, PSO caches, journals and run directories there. <base> is the VI_NATIVE_DATA_DIR CTest sets
// (tests/integration/*/CMakeLists.txt) or, for a manual run, a directory next to the executable: no test ever touches
// the real per-user data directory, and only <base>/<test> is ever deleted.
inline std::filesystem::path fresh_data_dir(std::wstring_view test) {
  static const std::filesystem::path base = [] {
    wchar_t buf[2048];
    const DWORD n = GetEnvironmentVariableW(vi::fs::kDataDirEnv, buf, static_cast<DWORD>(std::size(buf)));
    return n > 0 && n < std::size(buf) ? std::filesystem::path(std::wstring(buf, n)) : exe_dir() / L"a_validation_data";
  }();
  const std::filesystem::path dir = base / test;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  if (ec) fail("cannot empty the test data directory: " + ec.message());
  std::filesystem::create_directories(dir, ec);
  if (ec) fail("cannot create the test data directory: " + ec.message());
  if (!SetEnvironmentVariableW(vi::fs::kDataDirEnv, dir.c_str()))
    fail("SetEnvironmentVariableW: " + vi::win32_error_string(GetLastError()));
  return dir;
}

inline std::wstring quoted(const std::filesystem::path& p) { return L"\"" + p.wstring() + L"\""; }

// Starts one of the project's own executables (never a game) through procctl::launch_direct: a kill-on-close job, the
// child's console output in this test's log, no console window of its own. Elevated test runs may launch it too: the
// elevated-launch refusal protects games started through a platform, and an elevated token is one of the two ways to
// hold the ETW privilege these tests need.
inline procctl::LaunchedProcess launch(const std::filesystem::path& exe, const std::wstring& args,
                                       const procctl::KnobRequest& pre_resume = {}, UndoJournal* journal = nullptr) {
  procctl::LaunchPolicy p;
  p.allow_elevated_launch = true;
  p.journal = journal;
  p.create_no_window = true;
  for (auto [id, slot] : {std::pair{STD_OUTPUT_HANDLE, &p.std_output}, std::pair{STD_ERROR_HANDLE, &p.std_error}}) {
    const HANDLE h = GetStdHandle(id);
    if (h && h != INVALID_HANDLE_VALUE) *slot = h;
  }
  auto r = procctl::launch_direct(exe, args, exe.parent_path(), pre_resume, p);
  if (!r) fail("launch " + vi::to_utf8(exe.filename().wstring()) + ": " + procctl::to_string(r.error()));
  return std::move(*r);
}

// Exit code once the child has exited; nullopt when it is still running after `timeout` (releasing the
// LaunchedProcess then closes its job, which terminates it).
inline std::optional<uint32_t> wait_exit(const procctl::LaunchedProcess& p, std::chrono::milliseconds timeout) {
  const DWORD w = WaitForSingleObject(p.process.get(), static_cast<DWORD>(timeout.count()));
  if (w == WAIT_TIMEOUT) return std::nullopt;
  if (w != WAIT_OBJECT_0) fail("WaitForSingleObject: " + vi::win32_error_string(GetLastError()));
  DWORD code = 0;
  if (!GetExitCodeProcess(p.process.get(), &code))
    fail("GetExitCodeProcess: " + vi::win32_error_string(GetLastError()));
  return code;
}

inline std::string read_text(const std::filesystem::path& p) {
  auto text = vi::fs::read_file(p);
  if (!text) fail("cannot read " + vi::to_utf8(p.filename().wstring()) + ": " + text.error().message);
  return std::move(*text);
}

inline json::Value read_json(const std::filesystem::path& p) {
  auto v = json::parse(read_text(p));
  if (!v) fail(vi::to_utf8(p.filename().wstring()) + " is not valid JSON: " + json::to_string(v.error()));
  return std::move(*v);
}

// The JSON value at `path` (object keys), or a failure naming the path.
inline const json::Value& at(const json::Value& v, std::initializer_list<std::string_view> path) {
  const json::Value* cur = &v;
  std::string where;
  for (std::string_view k : path) {
    where += "/" + std::string(k);
    cur = cur->find(k);
    if (!cur) fail("missing JSON member " + where);
  }
  return *cur;
}

template <class T>
T parse_number(const vi::csv::Row& row, std::string_view column) {
  const auto f = row.get(column);
  if (!f) fail("CSV line " + std::to_string(row.line) + ": no column " + std::string(column));
  T v{};
  const auto [p, ec] = std::from_chars(f->data(), f->data() + f->size(), v);
  if (ec != std::errc() || p != f->data() + f->size())
    fail("CSV line " + std::to_string(row.line) + ": " + std::string(column) + " = '" + std::string(*f) + "'");
  return v;
}

// One measured frame of the renderer's frames_inproc.csv (src/refrender/frame_record.cpp). QPC ticks of the renderer
// process, the same clock as the ETW session's timestamps (PresentMon starts its real-time sessions on the QPC clock).
struct InprocFrame {
  uint32_t frame_id = 0;
  int64_t present_begin = 0, present_end = 0;
  uint32_t fg_frames_presented = 0;
};

inline std::vector<InprocFrame> read_inproc_frames(const std::filesystem::path& csv_path) {
  std::vector<InprocFrame> rows;
  const auto n = vi::csv::read(read_text(csv_path), [&](const vi::csv::Row& r) {
    rows.push_back({parse_number<uint32_t>(r, "frame_id"), parse_number<int64_t>(r, "qpc_present_begin"),
                    parse_number<int64_t>(r, "qpc_present_end"), parse_number<uint32_t>(r, "fg_frames_presented")});
    return true;
  });
  if (!n) fail("frames_inproc.csv line " + std::to_string(n.error().line) + ": " + n.error().message);
  for (size_t i = 1; i < rows.size(); ++i)
    if (rows[i].frame_id != rows[0].frame_id + i) fail("frames_inproc.csv: frame ids are not contiguous");
  return rows;
}

// Which in-process frames [first, first + count) the ETW app frames' provider frame ids cover. Ids after the measured
// frames up to `post_roll` of them are the renderer's post-roll frames (RunOptions::post_roll_frames): counted, never
// required - a capture never reports an application's last displayed present (vi/capture/capture.h stop()), which is
// why the renderer presents them.
struct Coverage {
  std::vector<uint32_t> missing;     // in-process frames without an ETW app frame
  std::vector<uint32_t> duplicated;  // in-process frames with more than one ETW app frame
  size_t post_roll = 0;              // ETW app frames of the post-roll frames
  size_t outside = 0;                // ETW app frames with an id after the post-roll frames
};

inline Coverage coverage(uint32_t first, size_t count, std::span<const uint32_t> etw_app_frame_ids,
                         uint32_t post_roll) {
  std::vector<uint32_t> seen(count, 0);
  Coverage c;
  for (uint32_t id : etw_app_frame_ids) {
    if (id < first) continue;  // warm-up frames, or no provider id (0)
    const uint64_t i = id - first;
    if (i >= count + post_roll) ++c.outside;
    else if (i >= count) ++c.post_roll;
    else ++seen[i];
  }
  for (size_t i = 0; i < count; ++i) {
    if (seen[i] == 0) c.missing.push_back(first + static_cast<uint32_t>(i));
    if (seen[i] > 1) c.duplicated.push_back(first + static_cast<uint32_t>(i));
  }
  return c;
}

// The tail rule of a live capture (vi/capture/capture.h EtwPresentCapture::stop): frames AFTER the measured window may
// be missing when the application exits (its final displayed present never gets a record, and presents still queued
// at exit may never complete); frames INSIDE the window may not. Before the capture released PresentData's deferred
// presents at the end of the trace and the renderer presented post-roll frames, the last 13..64 measured frames went
// missing (capture_oracle: 1007..1019 of 120..1019; tune_e2e_etw: 2576..2639).
inline bool window_complete(const Coverage& c) { return c.missing.empty() && c.duplicated.empty() && c.outside == 0; }

inline std::string id_list(std::span<const uint32_t> ids, size_t max = 12) {
  std::string s;
  for (size_t i = 0; i < ids.size() && i < max; ++i) s += (i ? "," : "") + std::to_string(ids[i]);
  if (ids.size() > max) s += ",... (" + std::to_string(ids.size()) + " total)";
  return s.empty() ? "none" : s;
}

}  // namespace vi::aval
