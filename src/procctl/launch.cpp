// vi::procctl launch: elevation policy, direct launch into a kill-on-close job, platform-URI launch.
#include "vi/procctl/launch.h"

#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <memory>
#include <vector>

#include "internal.h"
#include "vi/core/log.h"

namespace vi::procctl {

using namespace detail;

std::expected<bool, Error> token_is_elevated() {
  HANDLE raw = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw))
    return std::unexpected(from_win32(GetLastError(), "OpenProcessToken"));
  UniqueHandle token(raw);
  TOKEN_ELEVATION elevation{};
  DWORD size = 0;
  if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof elevation, &size))
    return std::unexpected(from_win32(GetLastError(), "GetTokenInformation(TokenElevation)"));
  return elevation.TokenIsElevated != 0;
}

namespace {

// Fail closed: an elevated token, or one whose elevation cannot be determined, refuses the launch.
Error check_elevation(const LaunchPolicy& policy) {
  auto elevated = policy.elevation_probe ? policy.elevation_probe() : token_is_elevated();
  if (!elevated)
    return make_error(Errc::refused, elevated.error().win32,
                      "launch refused: the token elevation could not be determined (" + elevated.error().message + ")");
  if (*elevated && !policy.allow_elevated_launch)
    return make_error(Errc::refused, 0,
                      "launch refused: this process is elevated, and the launched program (for a store URI: the "
                      "platform client and the game) would start elevated");
  return {};
}

std::wstring quote_arg(const std::wstring& s) {
  // CommandLineToArgvW rules for the program name: it may not contain quotes, so plain quoting is exact.
  return L"\"" + s + L"\"";
}

class AttributeList {
 public:
  explicit AttributeList(DWORD count) {
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, count, 0, &size);  // expected to fail with the required size
    storage_ = std::make_unique<std::byte[]>(size);
    list_ = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.get());
    if (!InitializeProcThreadAttributeList(list_, count, 0, &size)) {
      error_ = GetLastError();
      list_ = nullptr;
    }
  }
  ~AttributeList() {
    if (list_) DeleteProcThreadAttributeList(list_);
  }
  AttributeList(const AttributeList&) = delete;
  AttributeList& operator=(const AttributeList&) = delete;
  LPPROC_THREAD_ATTRIBUTE_LIST get() const { return list_; }
  DWORD error() const { return error_; }

 private:
  std::unique_ptr<std::byte[]> storage_;
  LPPROC_THREAD_ATTRIBUTE_LIST list_ = nullptr;
  DWORD error_ = 0;
};

bool valid_uri_scheme(std::wstring_view uri, std::wstring_view& scheme) {
  // RFC 3986 section 3.1: scheme = ALPHA *( ALPHA / DIGIT / "+" / "-" / "." ), terminated by ':'.
  const size_t colon = uri.find(L':');
  if (colon == std::wstring_view::npos || colon == 0) return false;
  scheme = uri.substr(0, colon);
  auto alpha = [](wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); };
  if (!alpha(scheme[0])) return false;
  for (wchar_t c : scheme)
    if (!alpha(c) && !(c >= L'0' && c <= L'9') && c != L'+' && c != L'-' && c != L'.') return false;
  // A single letter followed by ':' is a drive letter ("C:\..."), not a URI scheme.
  return scheme.size() > 1;
}

}  // namespace

std::expected<LaunchedProcess, Error> launch_direct(const std::filesystem::path& exe, std::wstring_view args,
                                                    const std::filesystem::path& cwd, const KnobRequest& pre_resume,
                                                    const LaunchPolicy& policy) {
  if (Error e = check_elevation(policy); e.failed()) return std::unexpected(e);
  if (policy.kernel_anti_cheat)
    return std::unexpected(make_error(Errc::refused, 0,
                                      "launch_direct refused: titles with kernel anti-cheat are launched through "
                                      "their platform (launch_uri) and never get a creation handle"));
  if (!pre_resume.empty() && !policy.journal)
    return std::unexpected(make_error(Errc::journal, 0, "pre-resume knobs need an UndoJournal"));
  // Error texts carry the file name only, never the absolute path (it can contain the user name).
  const std::string exe_name = to_utf8(exe.filename().wstring());

  UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
  if (!job) return std::unexpected(from_win32(GetLastError(), "CreateJobObjectW"));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;  // the ONLY limit
  if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits))
    return std::unexpected(from_win32(GetLastError(), "SetInformationJobObject"));

  // Inheritable copies of the requested std handles; the child inherits exactly these (HANDLE_LIST).
  std::vector<UniqueHandle> inherit_copies;
  HANDLE std_handles[3] = {nullptr, nullptr, nullptr};
  const NativeHandle requested[3] = {policy.std_input, policy.std_output, policy.std_error};
  for (int i = 0; i < 3; ++i) {
    if (!requested[i]) continue;
    // Reuse the copy when the same handle is passed twice (HANDLE_LIST must not contain duplicates).
    for (int j = 0; j < i; ++j)
      if (requested[j] == requested[i]) std_handles[i] = std_handles[j];
    if (std_handles[i]) continue;
    HANDLE dup = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), static_cast<HANDLE>(requested[i]), GetCurrentProcess(), &dup, 0, TRUE,
                         DUPLICATE_SAME_ACCESS))
      return std::unexpected(from_win32(GetLastError(), "DuplicateHandle(std handle)"));
    inherit_copies.emplace_back(dup);
    std_handles[i] = dup;
  }
  std::vector<HANDLE> handle_list;
  for (const auto& h : inherit_copies) handle_list.push_back(h.get());

  AttributeList attrs(handle_list.empty() ? 1 : 2);
  if (!attrs.get()) return std::unexpected(from_win32(attrs.error(), "InitializeProcThreadAttributeList"));
  HANDLE job_value = job.get();
  if (!UpdateProcThreadAttribute(attrs.get(), 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_value, sizeof job_value, nullptr,
                                 nullptr))
    return std::unexpected(from_win32(GetLastError(), "UpdateProcThreadAttribute(JOB_LIST)"));
  if (!handle_list.empty() &&
      !UpdateProcThreadAttribute(attrs.get(), 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handle_list.data(),
                                 handle_list.size() * sizeof(HANDLE), nullptr, nullptr))
    return std::unexpected(from_win32(GetLastError(), "UpdateProcThreadAttribute(HANDLE_LIST)"));

  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof si;
  si.lpAttributeList = attrs.get();
  if (!handle_list.empty()) {
    si.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = std_handles[0];
    si.StartupInfo.hStdOutput = std_handles[1];
    si.StartupInfo.hStdError = std_handles[2];
  }
  std::wstring cmdline = quote_arg(exe.wstring());
  if (!args.empty()) {
    cmdline += L' ';
    cmdline += args;
  }
  DWORD flags = CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
  if (policy.create_no_window) flags |= CREATE_NO_WINDOW;
  PROCESS_INFORMATION pi{};
  const std::wstring cwd_str = cwd.wstring();
  if (!CreateProcessW(exe.c_str(), cmdline.data(), nullptr, nullptr, handle_list.empty() ? FALSE : TRUE, flags, nullptr,
                      cwd_str.empty() ? nullptr : cwd_str.c_str(), &si.StartupInfo, &pi))
    return std::unexpected(from_win32(GetLastError(), "CreateProcessW(" + exe_name + ")"));
  UniqueHandle full_process(pi.hProcess);  // PROCESS_ALL_ACCESS creation handles: closed before returning
  UniqueHandle full_thread(pi.hThread);
  inherit_copies.clear();  // the child has its own copies now

  // From here on, any failure closes the job, which kills the still-suspended child (KILL_ON_JOB_CLOSE).
  LaunchedProcess out;
  out.identity.pid = pi.dwProcessId;
  auto ct = create_time_of(full_process.get());
  if (!ct) return std::unexpected(ct.error());
  out.identity.create_time = *ct;
  uint32_t path_err = 0;
  out.identity.image_path = image_path_of(full_process.get(), &path_err);
  out.identity.image_name = out.identity.image_path.empty() ? exe.filename().wstring() : file_name_of(out.identity.image_path);

  if (!pre_resume.empty()) {
    ApplyPolicy ap;
    ap.max_tier = Tier::T3_SetInformation;
    ap.anti_cheat = false;
    ap.journal = policy.journal;
    out.knobs = apply_on_handle(full_process.get(), Tier::T3_SetInformation, out.identity, pre_resume, ap);
    if (out.knobs.error.failed())  // journal or identity failure: nothing was applied, do not start the child
      return std::unexpected(out.knobs.error);
  }
  if (ResumeThread(full_thread.get()) == static_cast<DWORD>(-1))
    return std::unexpected(from_win32(GetLastError(), "ResumeThread"));
  full_thread.reset();

  HANDLE limited = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), full_process.get(), GetCurrentProcess(), &limited,
                       access_mask(Tier::T1_QueryLimited), FALSE, 0))
    return std::unexpected(from_win32(GetLastError(), "DuplicateHandle(T1)"));
  out.process.reset(limited);
  full_process.reset();
  out.job = std::move(job);
  return out;
}

std::expected<void, Error> launch_uri(std::wstring_view uri, const LaunchPolicy& policy) {
  if (Error e = check_elevation(policy); e.failed()) return std::unexpected(e);
  std::wstring_view scheme;
  if (!valid_uri_scheme(uri, scheme))
    return std::unexpected(make_error(Errc::invalid_request, 0, "launch_uri: not an absolute URI with a scheme"));
  if (iequals(scheme, L"file"))
    return std::unexpected(make_error(Errc::invalid_request, 0, "launch_uri: file: URIs are not launched"));

  ShellLaunchRequest req;
  req.verb = L"open";
  req.uri = std::wstring(uri);
  // NOASYNC: return only when the invoke has completed; no SEE_MASK_NOCLOSEPROCESS: never obtain a process handle.
  req.mask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  if (policy.shell_execute) return policy.shell_execute(req);

  // ShellExecuteExW can delegate to Shell extensions, which need COM (MS Learn: ShellExecuteExW remarks).
  const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  SHELLEXECUTEINFOW sei{};
  sei.cbSize = sizeof sei;
  sei.fMask = req.mask;
  sei.lpVerb = req.verb.c_str();
  sei.lpFile = req.uri.c_str();
  sei.nShow = SW_SHOWNORMAL;
  const BOOL ok = ShellExecuteExW(&sei);
  const DWORD err = ok ? 0 : GetLastError();
  if (SUCCEEDED(co)) CoUninitialize();
  if (!ok) return std::unexpected(from_win32(err, "ShellExecuteExW"));
  return {};
}

}  // namespace vi::procctl
