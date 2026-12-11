#pragma once
// Helpers for the vi_tune CLI tests: run the real vi_tune.exe with piped stdio (no console window: CREATE_NO_WINDOW),
// and the test's own data directory. ctest points VI_DATA_DIR into the build tree; the child inherits it, so no
// test ever touches the real per-user data directory.
#include <windows.h>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/sha256.h"
#include "vi/core/win.h"

namespace vi::tune::cli_test {

inline std::filesystem::path data_dir() {
  wchar_t buf[2] = {};
  if (GetEnvironmentVariableW(vi::fs::kDataDirEnv, buf, 2) == 0)
    throw std::runtime_error("VI_DATA_DIR is not set: run this test through ctest");
  return vi::fs::data_dir();
}

// Removes `sub` below the test data directory and creates it again (empty).
inline std::filesystem::path fresh_dir(const std::filesystem::path& sub) {
  const auto p = data_dir() / sub;
  std::error_code ec;
  std::filesystem::remove_all(p, ec);
  std::filesystem::create_directories(p);
  return p;
}

inline std::string read_text(const std::filesystem::path& p) {
  auto r = vi::fs::read_file(p);
  return r ? *r : std::string();
}

// vi::fs::atomic_write itself retries a target that another process briefly holds (a scanner or an indexer reading
// the file the test has just written).
inline void write_text(const std::filesystem::path& p, std::string_view s) {
  std::filesystem::create_directories(p.parent_path());
  if (const auto w = vi::fs::atomic_write(p, s); !w)
    throw std::runtime_error("cannot write a test file: " + w.error().message);
}

inline std::string file_sha256(const std::filesystem::path& p) { return vi::sha256_hex(read_text(p)); }

inline json::Value parse_json(const std::string& text) {
  auto v = json::parse(text);
  if (!v) throw std::runtime_error("invalid JSON: " + json::to_string(v.error()));
  return std::move(*v);
}

struct Result {
  int exit_code = -1;
  std::string out, err;
};

inline std::wstring quote(const std::wstring& a) {
  std::wstring q = L"\"";
  for (wchar_t c : a) {
    if (c == L'"') q += L'\\';
    q += c;
  }
  return q + L"\"";
}

// Runs `vi_tune.exe args...`, feeding `input` on stdin (then EOF).
inline Result run_vi_tune(const std::vector<std::string>& args, const std::string& input = {}, DWORD timeout_ms = 600000) {
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr, err_r = nullptr, err_w = nullptr;
  if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0) || !CreatePipe(&err_r, &err_w, &sa, 0))
    throw std::runtime_error("CreatePipe failed");
  vi::UniqueHandle ir(in_r), iw(in_w), orh(out_r), ow(out_w), er(err_r), ew(err_w);
  SetHandleInformation(iw.get(), HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(orh.get(), HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(er.get(), HANDLE_FLAG_INHERIT, 0);
  std::wstring cmd = quote(VI_TUNE_EXE);
  for (const std::string& a : args) cmd += L" " + quote(vi::to_wide(a));
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = ir.get();
  si.hStdOutput = ow.get();
  si.hStdError = ew.get();
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    throw std::runtime_error("cannot start vi_tune.exe");
  vi::UniqueHandle proc(pi.hProcess), thread(pi.hThread);
  ir.reset();
  ow.reset();
  ew.reset();
  Result r;
  auto drain = [](HANDLE h, std::string& sink) {
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof buf, &got, nullptr) && got) sink.append(buf, got);
  };
  std::thread t_out(drain, orh.get(), std::ref(r.out)), t_err(drain, er.get(), std::ref(r.err));
  DWORD written = 0;
  if (!input.empty()) WriteFile(iw.get(), input.data(), static_cast<DWORD>(input.size()), &written, nullptr);
  iw.reset();
  const DWORD w = WaitForSingleObject(proc.get(), timeout_ms);
  if (w != WAIT_OBJECT_0) TerminateProcess(proc.get(), 9);  // our own child only
  t_out.join();
  t_err.join();
  DWORD code = 0;
  GetExitCodeProcess(proc.get(), &code);
  r.exit_code = w == WAIT_OBJECT_0 ? static_cast<int>(code) : -1;
  return r;
}

}  // namespace vi::tune::cli_test
