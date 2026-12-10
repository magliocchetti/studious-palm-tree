#pragma once
// Shared helpers for tests/unit/procctl and its helper executables (vi_procctl_child.exe / procctl_dummy.exe).
//
// SAFETY: every process these helpers create runs inside a job object with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE owned
// by the test, so every child (and grandchild) dies when the test closes the job or exits for any reason. Tests act
// only on these children and on themselves. Nothing is ever launched from an elevated token: Child::spawn skips the
// calling test case (VI_SKIP) when the test process is elevated.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "vi/core/fs.h"
#include "vi/core/json.h"
#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/core/win.h"
#include "vi/procctl/launch.h"
#include "vi/procctl/power_mode.h"

#include <sddl.h>  // ConvertSidToStringSidW / ConvertStringSecurityDescriptorToSecurityDescriptorW (sddl.h:278, :324)

namespace vi::procctl::testing {

// Throws vi::test::Skip when this test process runs elevated (or its elevation cannot be read): procctl's rule is
// that nothing is launched from an elevated token, and the tests follow it for their own helper children too.
inline void skip_if_elevated() {
  auto elevated = token_is_elevated();
  if (!elevated) VI_SKIP("token elevation unreadable: refusing to launch test children (" + elevated.error().message + ")");
  if (*elevated) VI_SKIP("this test process is elevated: procctl tests never launch children from an elevated token");
}

// Security descriptor of a test child whose DACL grants the current user ONLY `access` (e.g. the T2 mask): an
// OpenProcess asking for more is denied, which is how an anti-cheat ObRegisterCallbacks filter that strips
// PROCESS_SET_INFORMATION looks from user mode. The creator still gets the PROCESS_ALL_ACCESS creation handle (MS Learn,
// "Process Security and Access Rights"), and the job's KILL_ON_JOB_CLOSE needs no handle right at all.
class RestrictedProcessSd {
 public:
  explicit RestrictedProcessSd(uint32_t access) {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return;
    UniqueHandle token(raw);
    DWORD size = 0;
    GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
    if (size == 0) return;
    std::vector<std::byte> buf(size);
    if (!GetTokenInformation(token.get(), TokenUser, buf.data(), size, &size)) return;
    wchar_t* sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(buf.data())->User.Sid, &sid)) return;
    wchar_t mask[16];
    std::swprintf(mask, 16, L"0x%X", access);
    const std::wstring sddl = std::wstring(L"D:(A;;") + mask + L";;;" + sid + L")";
    LocalFree(sid);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd_, nullptr)) sd_ = nullptr;
    sa_.nLength = sizeof sa_;
    sa_.lpSecurityDescriptor = sd_;
    sa_.bInheritHandle = FALSE;
  }
  ~RestrictedProcessSd() {
    if (sd_) LocalFree(sd_);
  }
  RestrictedProcessSd(const RestrictedProcessSd&) = delete;
  RestrictedProcessSd& operator=(const RestrictedProcessSd&) = delete;
  bool valid() const { return sd_ != nullptr; }
  SECURITY_ATTRIBUTES* attributes() { return sd_ ? &sa_ : nullptr; }

 private:
  PSECURITY_DESCRIPTOR sd_ = nullptr;
  SECURITY_ATTRIBUTES sa_{};
};

inline std::filesystem::path bin_dir() {
  std::wstring buf(32768, L'\0');
  const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  buf.resize(n);
  return std::filesystem::path(buf).parent_path();
}
// Helper names: vi_procctl_child matches the shaper's "vi_*" exclusion on purpose; procctl_dummy does not.
inline std::filesystem::path child_exe() { return bin_dir() / L"vi_procctl_child.exe"; }
inline std::filesystem::path dummy_exe() { return bin_dir() / L"procctl_dummy.exe"; }

// A fresh, empty directory under %VI_NATIVE_DATA_DIR% (set by CMake to the build tree for every procctl test). Never
// the owner's real data directory: an exe started by hand without the variable skips the calling case instead of
// emptying / writing directories under %LOCALAPPDATA%\VI-Native (vi/core/fs.h: tests never touch it).
inline std::filesystem::path fresh_dir(const std::wstring& name) {
  wchar_t probe[2];
  if (GetEnvironmentVariableW(vi::fs::kDataDirEnv, probe, 2) == 0)  // unset or empty: data_dir() would be the real one
    VI_SKIP("VI_NATIVE_DATA_DIR not set by the runner (exe started outside CTest): refusing the real data directory");
  const std::filesystem::path p = vi::fs::data_dir() / name;
  std::error_code ec;
  std::filesystem::remove_all(p, ec);
  std::filesystem::create_directories(p, ec);
  return p;
}

// Job with JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE: closing it kills every process inside. get() is nullptr unless the
// limit is really in place (Child::spawn refuses to start anything without it).
class TestJob {
 public:
  TestJob() : job_(CreateJobObjectW(nullptr, nullptr)) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job_ && !SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &info, sizeof info))
      job_.reset();
  }
  HANDLE get() const { return job_.get(); }
  void close() { job_.reset(); }

 private:
  UniqueHandle job_;
};

// Anonymous pipes for a child's stdin/stdout. Parent ends are never inheritable; the child ends are handed to the
// spawner, which passes them through PROC_THREAD_ATTRIBUTE_HANDLE_LIST.
class Pipes {
 public:
  bool create() {
    HANDLE r = nullptr, w = nullptr;
    if (!CreatePipe(&r, &w, nullptr, 0)) return false;
    child_in_.reset(r);
    parent_in_.reset(w);
    if (!CreatePipe(&r, &w, nullptr, 0)) return false;
    parent_out_.reset(r);
    child_out_.reset(w);
    return true;
  }
  HANDLE child_stdin() const { return child_in_.get(); }
  HANDLE child_stdout() const { return child_out_.get(); }
  void close_child_ends() {
    child_in_.reset();
    child_out_.reset();
  }
  bool send(std::string_view line) {
    if (!parent_in_) return false;
    std::string s(line);
    s += '\n';
    DWORD written = 0;
    return WriteFile(parent_in_.get(), s.data(), static_cast<DWORD>(s.size()), &written, nullptr) && written == s.size();
  }
  void close_stdin() { parent_in_.reset(); }
  // One '\n'-terminated line (without the '\r\n'), or nullopt on timeout / broken pipe.
  std::optional<std::string> read_line(std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
      if (const size_t nl = buf_.find('\n'); nl != std::string::npos) {
        std::string line = buf_.substr(0, nl);
        buf_.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return line;
      }
      DWORD avail = 0;
      if (!PeekNamedPipe(parent_out_.get(), nullptr, 0, nullptr, &avail, nullptr)) return std::nullopt;
      if (avail) {
        std::string chunk(avail, '\0');
        DWORD got = 0;
        if (!ReadFile(parent_out_.get(), chunk.data(), avail, &got, nullptr)) return std::nullopt;
        buf_.append(chunk.data(), got);
        continue;
      }
      if (std::chrono::steady_clock::now() >= deadline) return std::nullopt;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }

 private:
  UniqueHandle child_in_, parent_in_, parent_out_, child_out_;
  std::string buf_;
};

// Creates `exe` with exactly the listed std handles inherited and (when `job` is set) inside `job` from its first
// instruction. `process_sa` (optional) sets the new process object's security descriptor. Returns the
// PROCESS_INFORMATION handles (caller owns them).
inline bool spawn_process(const std::filesystem::path& exe, const std::wstring& args, HANDLE job, HANDLE std_in,
                          HANDLE std_out, HANDLE std_err, PROCESS_INFORMATION& pi,
                          SECURITY_ATTRIBUTES* process_sa = nullptr) {
  std::vector<HANDLE> inherit;
  for (HANDLE h : {std_in, std_out, std_err}) {
    if (!h || h == INVALID_HANDLE_VALUE) continue;
    if (std::find(inherit.begin(), inherit.end(), h) != inherit.end()) continue;
    SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    inherit.push_back(h);
  }
  const DWORD count = (job ? 1u : 0u) + (inherit.empty() ? 0u : 1u);
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, count ? count : 1, 0, &size);
  std::vector<std::byte> storage(size);
  auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(list, count ? count : 1, 0, &size)) return false;
  HANDLE job_value = job;
  bool ok = true;
  if (job) ok = ok && UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_value, sizeof job_value, nullptr, nullptr);
  if (!inherit.empty())
    ok = ok && UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(),
                                         inherit.size() * sizeof(HANDLE), nullptr, nullptr);
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  si.lpAttributeList = list;
  if (!inherit.empty()) {
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = std_in;
    si.StartupInfo.hStdOutput = std_out;
    si.StartupInfo.hStdError = std_err;
  }
  std::wstring cmd = L"\"" + exe.wstring() + L"\"";
  if (!args.empty()) cmd += L" " + args;
  if (ok)
    ok = CreateProcessW(exe.c_str(), cmd.data(), process_sa, nullptr, inherit.empty() ? FALSE : TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &si.StartupInfo, &pi) != FALSE;
  const DWORD err = GetLastError();
  DeleteProcThreadAttributeList(list);
  for (HANDLE h : inherit) SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
  SetLastError(err);
  return ok;
}

// A helper child (vi_procctl_child.exe / procctl_dummy.exe) driven line by line over pipes.
class Child {
 public:
  // `granted_access` (optional): the child's process DACL grants the current user only these rights (see
  // RestrictedProcessSd). Skips the calling test case when this process is elevated.
  static std::unique_ptr<Child> spawn(const std::filesystem::path& exe, HANDLE job, const std::wstring& args = {},
                                      std::optional<uint32_t> granted_access = std::nullopt) {
    skip_if_elevated();
    if (!job) return nullptr;  // every test child lives in a KILL_ON_JOB_CLOSE job
    std::optional<RestrictedProcessSd> sd;
    if (granted_access) {
      sd.emplace(*granted_access);
      if (!sd->valid()) return nullptr;
    }
    auto c = std::unique_ptr<Child>(new Child());
    if (!c->pipes_.create()) return nullptr;
    // stderr: the test's own stderr, so the child's diagnostics show up in the ctest log.
    HANDLE err_dup = nullptr;
    HANDLE parent_err = GetStdHandle(STD_ERROR_HANDLE);
    if (parent_err && parent_err != INVALID_HANDLE_VALUE)
      DuplicateHandle(GetCurrentProcess(), parent_err, GetCurrentProcess(), &err_dup, 0, FALSE, DUPLICATE_SAME_ACCESS);
    UniqueHandle err_owner(err_dup);
    PROCESS_INFORMATION pi{};
    if (!spawn_process(exe, args, job, c->pipes_.child_stdin(), c->pipes_.child_stdout(), err_dup, pi,
                       sd ? sd->attributes() : nullptr))
      return nullptr;
    c->process_.reset(pi.hProcess);
    CloseHandle(pi.hThread);
    c->pid_ = pi.dwProcessId;
    c->pipes_.close_child_ends();
    return c;
  }
  ~Child() { pipes_.close_stdin(); }  // EOF: the child exits; the job kills it otherwise

  uint32_t pid() const { return pid_; }
  HANDLE process() const { return process_.get(); }
  void close_process_handle() { process_.reset(); }
  bool send(std::string_view line) { return pipes_.send(line); }
  void close_stdin() { pipes_.close_stdin(); }
  std::optional<std::string> read_line(std::chrono::milliseconds t = std::chrono::seconds(60)) {
    return pipes_.read_line(t);
  }
  // Sends `cmd`, parses the one-line JSON reply (null Value on failure).
  json::Value request(std::string_view cmd = "report") {
    if (!send(cmd)) return {};
    auto line = read_line();
    if (!line) return {};
    auto v = json::parse(*line);
    return v ? *v : json::Value{};
  }
  bool wait_exit(std::chrono::milliseconds t) {
    return process_ && WaitForSingleObject(process_.get(), static_cast<DWORD>(t.count())) == WAIT_OBJECT_0;
  }

 private:
  Child() = default;
  Pipes pipes_;
  UniqueHandle process_;
  uint32_t pid_ = 0;
};

// ---- child-report accessors ---------------------------------------------------------------------------------------
inline std::optional<uint64_t> json_u64(const json::Value& v, std::string_view key) {
  const auto* x = v.find(key);
  return x ? x->as_uint64() : std::nullopt;
}
inline std::optional<std::vector<uint32_t>> json_ids(const json::Value* v) {
  if (!v || !v->as_array()) return std::nullopt;
  std::vector<uint32_t> out;
  for (const auto& e : *v->as_array()) {
    auto u = e.as_uint64();
    if (!u) return std::nullopt;
    out.push_back(static_cast<uint32_t>(*u));
  }
  return out;
}
// The ProcessState a child reported about itself (only the fields it could read).
inline ProcessState reported_state(const json::Value& rep) {
  ProcessState s;
  if (auto p = json_u64(rep, "priority_class")) s.priority_class = static_cast<uint32_t>(*p);
  s.default_cpu_sets = json_ids(rep.find("default_cpu_sets"));
  if (const auto* pt = rep.find("power_throttling")) {
    runtime::PowerThrottlingState t;
    t.version = static_cast<uint32_t>(json_u64(*pt, "version").value_or(0));
    t.control_mask = static_cast<uint32_t>(json_u64(*pt, "control_mask").value_or(0));
    t.state_mask = static_cast<uint32_t>(json_u64(*pt, "state_mask").value_or(0));
    s.power_throttling = t;
  }
  if (auto m = json_u64(rep, "memory_priority")) s.memory_priority = static_cast<uint32_t>(*m);
  return s;
}

// ---- fake power API (file backed so a crashed child and the test share its state) ----------------------------------
// File content: "<ac-guid> <dc-guid>\n".
class FilePowerApi final : public PowerApi {
 public:
  explicit FilePowerApi(std::filesystem::path file) : file_(std::move(file)) {}
  static bool init(const std::filesystem::path& file, PowerMode ac, PowerMode dc) {
    const std::string s = to_string(to_guid(ac)) + " " + to_string(to_guid(dc)) + "\n";
    return vi::fs::atomic_write(file, std::string_view(s)).has_value();
  }
  std::function<void()> on_set;  // called before every set (in-process assertions)
  uint32_t fail_get_ac = 0;       // nonzero: get_ac returns this error
  uint32_t fail_set = 0;          // nonzero: every set returns this error and changes nothing
  int set_calls = 0;

  uint32_t get_ac(PowerModeGuid& out) override {
    if (fail_get_ac) return fail_get_ac;
    return read(0, out);
  }
  uint32_t get_dc(PowerModeGuid& out) override { return read(1, out); }
  uint32_t set_ac(const PowerModeGuid& g) override { return write(0, g); }
  uint32_t set_dc(const PowerModeGuid& g) override { return write(1, g); }

  std::optional<PowerModeGuid> side(int i) {
    PowerModeGuid g;
    if (read(i, g) != 0) return std::nullopt;
    return g;
  }

 private:
  uint32_t read(int i, PowerModeGuid& out) {
    auto text = vi::fs::read_file(file_);
    if (!text || text->size() < 73) return ERROR_FILE_NOT_FOUND;
    auto g = parse_power_mode_guid(std::string_view(*text).substr(static_cast<size_t>(i) * 37, 36));
    if (!g) return ERROR_INVALID_DATA;
    out = *g;
    return 0;
  }
  uint32_t write(int i, const PowerModeGuid& g) {
    ++set_calls;
    if (on_set) on_set();
    if (fail_set) return fail_set;
    PowerModeGuid ac, dc;
    if (read(0, ac) != 0 || read(1, dc) != 0) return ERROR_INVALID_DATA;
    (i == 0 ? ac : dc) = g;
    const std::string s = to_string(ac) + " " + to_string(dc) + "\n";
    // A freshly written file can be briefly held by an on-access scanner: retry sharing/access errors a few times.
    uint32_t last = 0;
    for (int attempt = 0; attempt < 20; ++attempt) {
      auto r = vi::fs::atomic_write(file_, std::string_view(s));
      if (r) return 0;
      last = r.error().win32 ? r.error().win32 : static_cast<uint32_t>(ERROR_WRITE_FAULT);
      std::fprintf(stderr, "FilePowerApi: write attempt %d failed: %s\n", attempt + 1, r.error().message.c_str());
      if (last != ERROR_SHARING_VIOLATION && last != ERROR_ACCESS_DENIED && last != ERROR_UNABLE_TO_REMOVE_REPLACED &&
          last != ERROR_LOCK_VIOLATION)
        break;
      Sleep(50);
    }
    return last;
  }
  std::filesystem::path file_;
};

}  // namespace vi::procctl::testing
