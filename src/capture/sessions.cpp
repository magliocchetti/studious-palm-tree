// Stale ETW session hygiene (docs/PHASE1_DESIGN.md "capture" (3)): a crashed vi_capture leaves its real-time
// session "VI-Capture-<pid>" running (ETW sessions outlive their controller). Only such sessions whose pid is
// dead, or reused by an unrelated image, are stopped; a live second instance is never touched.
#include <windows.h>
// evntrace.h after windows.h (EVENT_TRACE_PROPERTIES, QueryAllTracesW, ControlTraceW).
#include <evntrace.h>

#include <algorithm>
#include <cwctype>
#include <mutex>
#include <set>

#include "internal.h"
#include "vi/capture/capture.h"

namespace vi::capture {

namespace detail {

namespace {
std::mutex g_registry_mu;
std::set<std::wstring, std::less<>> g_registry;
}  // namespace

bool register_session_name(const std::wstring& name) {
  std::lock_guard lk(g_registry_mu);
  return g_registry.insert(name).second;
}

void unregister_session_name(const std::wstring& name) {
  std::lock_guard lk(g_registry_mu);
  g_registry.erase(name);
}

bool session_name_owned(std::wstring_view name) {
  std::lock_guard lk(g_registry_mu);
  return g_registry.find(name) != g_registry.end();
}

}  // namespace detail

namespace {

// prefix + decimal pid, nothing else: no sign, no leading zero, no trailing text, fits in uint32, pid != 0.
std::optional<uint32_t> parse_session_pid(std::wstring_view name, std::wstring_view prefix) {
  if (prefix.empty() || name.size() <= prefix.size() || name.substr(0, prefix.size()) != prefix) return std::nullopt;
  const std::wstring_view digits = name.substr(prefix.size());
  if (digits.size() > 10 || digits.front() == L'0') return std::nullopt;
  uint64_t v = 0;
  for (wchar_t ch : digits) {
    if (ch < L'0' || ch > L'9') return std::nullopt;
    v = v * 10 + static_cast<uint64_t>(ch - L'0');
  }
  if (v == 0 || v > UINT32_MAX) return std::nullopt;
  return static_cast<uint32_t>(v);
}

bool iends_with(std::wstring_view s, std::wstring_view suffix) {
  if (s.size() < suffix.size()) return false;
  for (size_t i = 0; i < suffix.size(); ++i) {
    if (std::towlower(s[s.size() - suffix.size() + i]) != std::towlower(suffix[i])) return false;
  }
  return true;
}

bool istarts_with(std::wstring_view s, std::wstring_view prefix) {
  if (s.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (std::towlower(s[i]) != std::towlower(prefix[i])) return false;
  }
  return true;
}

// Room for a session name and a log file name of up to 1024 wide characters each (QueryAllTracesW example on
// Microsoft Learn sizes its buffers the same way).
constexpr ULONG kMaxNameChars = 1024;
constexpr size_t kPropsBytes = sizeof(EVENT_TRACE_PROPERTIES) + 2 * kMaxNameChars * sizeof(wchar_t);
static_assert(kPropsBytes % alignof(EVENT_TRACE_PROPERTIES) == 0);

struct PropsBlock {
  std::vector<uint64_t> storage;  // 8-byte aligned backing store for EVENT_TRACE_PROPERTIES + names
  explicit PropsBlock(size_t count) : storage((kPropsBytes * count + 7) / 8, 0) {
    for (size_t i = 0; i < count; ++i) {
      auto* p = at(i);
      p->Wnode.BufferSize = static_cast<ULONG>(kPropsBytes);
      p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
      p->LogFileNameOffset = static_cast<ULONG>(sizeof(EVENT_TRACE_PROPERTIES) + kMaxNameChars * sizeof(wchar_t));
    }
  }
  EVENT_TRACE_PROPERTIES* at(size_t i) {
    return reinterpret_cast<EVENT_TRACE_PROPERTIES*>(reinterpret_cast<std::byte*>(storage.data()) + i * kPropsBytes);
  }
};

}  // namespace

bool is_capture_image_name(std::wstring_view image) {
  if (!iends_with(image, L".exe")) return false;
  return istarts_with(image, L"vi_") || istarts_with(image, L"test_capture_");
}

std::vector<StaleSessionDecision> plan_stale_sessions(std::span<const std::wstring> session_names,
                                                      std::wstring_view prefix, uint32_t own_pid,
                                                      const std::function<ProcessLiveness(uint32_t)>& liveness,
                                                      const std::function<bool(std::wstring_view)>& owned) {
  std::vector<StaleSessionDecision> out;
  for (const auto& name : session_names) {
    const auto pid = parse_session_pid(name, prefix);
    if (!pid) continue;  // not one of ours: never reported, never touched
    StaleSessionDecision d;
    d.name = name;
    d.pid = *pid;
    if (owned && owned(name)) {
      d.reason = "active session of this process";
    } else if (*pid == own_pid) {
      // Same pid as this process but not started by it: left over by an earlier process with this pid.
      d.stop = true;
      d.reason = "stale: same pid as this process but not started by it";
    } else {
      switch (liveness ? liveness(*pid) : ProcessLiveness::Unknown) {
        case ProcessLiveness::NotRunning:
          d.stop = true;
          d.reason = "stale: process is not running";
          break;
        case ProcessLiveness::RunningOther:
          d.stop = true;
          d.reason = "stale: pid reused by an unrelated image";
          break;
        case ProcessLiveness::RunningOurs:
          d.reason = "live capture instance";
          break;
        case ProcessLiveness::Unknown:
          d.reason = "liveness unknown: left alone";
          break;
      }
    }
    out.push_back(std::move(d));
  }
  return out;
}

StaleSessionReport stop_stale_sessions(std::wstring_view prefix) {
  StaleSessionReport report;

  std::vector<std::wstring> names;
  // QueryAllTracesW (Microsoft Learn): PropertyArrayCount <= 64 traditionally; on Windows 10+ it may be larger and
  // ERROR_MORE_DATA reports the real session count. Sessions can appear between calls, so retry a few times.
  ULONG capacity = 64;
  bool listed = false;
  for (int attempt = 0; attempt < 4 && !listed; ++attempt) {
    PropsBlock block(capacity);
    std::vector<EVENT_TRACE_PROPERTIES*> ptrs(capacity);
    for (ULONG i = 0; i < capacity; ++i) ptrs[i] = block.at(i);
    ULONG count = 0;
    const ULONG status = QueryAllTracesW(ptrs.data(), capacity, &count);
    if (status == ERROR_MORE_DATA && count > capacity) {
      capacity = count;
      continue;
    }
    if (status != ERROR_SUCCESS && status != ERROR_MORE_DATA) {
      report.query_error = status;
      return report;
    }
    const ULONG n = std::min(count, capacity);
    for (ULONG i = 0; i < n; ++i) {
      const auto* p = ptrs[i];
      if (p->LoggerNameOffset == 0 || p->LoggerNameOffset >= kPropsBytes) continue;
      const auto* name = reinterpret_cast<const wchar_t*>(reinterpret_cast<const std::byte*>(p) + p->LoggerNameOffset);
      const size_t max_chars = (kPropsBytes - p->LoggerNameOffset) / sizeof(wchar_t);
      names.emplace_back(name, wcsnlen(name, max_chars));
    }
    listed = true;
  }
  if (!listed) {
    // The session count kept growing between calls: decide nothing rather than act on a partial list.
    report.query_error = ERROR_MORE_DATA;
    return report;
  }

  // One snapshot for every liveness question.
  const auto procs = detail::snapshot_processes();
  auto liveness = [&procs](uint32_t pid) {
    if (!procs) return ProcessLiveness::Unknown;
    for (const auto& p : *procs) {
      if (p.pid == pid) return is_capture_image_name(p.exe) ? ProcessLiveness::RunningOurs : ProcessLiveness::RunningOther;
    }
    return ProcessLiveness::NotRunning;
  };
  report.decisions = plan_stale_sessions(names, prefix, GetCurrentProcessId(), liveness, detail::session_name_owned);

  for (const auto& d : report.decisions) {
    if (!d.stop) continue;
    PropsBlock block(1);
    const ULONG status = ControlTraceW(0, d.name.c_str(), block.at(0), EVENT_TRACE_CONTROL_STOP);
    if (status != ERROR_SUCCESS) report.stop_errors.emplace_back(d.name, status);
  }
  return report;
}

}  // namespace vi::capture
