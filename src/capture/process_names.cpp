// Process enumeration through Toolhelp32 (no process handles): name lookups for real-time capture, the
// stale-session liveness probe and vi_capture --process-name.
#include <windows.h>
// tlhelp32.h needs <windows.h> first.
#include <tlhelp32.h>

#include <cwctype>

#include "internal.h"
#include "vi/capture/capture.h"
#include "vi/core/win.h"

namespace vi::capture {

namespace detail {

std::optional<std::vector<ProcessEntry>> snapshot_processes() {
  UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (!snap) return std::nullopt;
  std::vector<ProcessEntry> out;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);
  if (!Process32FirstW(snap.get(), &pe)) return std::nullopt;
  do {
    ProcessEntry e;
    e.pid = pe.th32ProcessID;
    e.parent_pid = pe.th32ParentProcessID;
    e.exe.assign(pe.szExeFile, wcsnlen(pe.szExeFile, MAX_PATH));
    out.push_back(std::move(e));
    pe.dwSize = sizeof(pe);
  } while (Process32NextW(snap.get(), &pe));
  return out;
}

}  // namespace detail

namespace {

bool iequals(std::wstring_view a, std::wstring_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::towlower(a[i]) != std::towlower(b[i])) return false;
  }
  return true;
}

}  // namespace

std::vector<uint32_t> find_processes_by_name(std::wstring_view exe_name) {
  std::vector<uint32_t> out;
  auto procs = detail::snapshot_processes();
  if (!procs) return out;
  for (const auto& p : *procs) {
    if (p.pid != 0 && iequals(p.exe, exe_name)) out.push_back(p.pid);
  }
  return out;
}

}  // namespace vi::capture
