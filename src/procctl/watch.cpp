// vi::procctl watching: ExitWatcher, Game Mode / CPU-set allocation query, foreground PID, WM_CLOSE requests.
#include <algorithm>
#include <cstring>
#include <thread>

#include "internal.h"
#include "vi/core/log.h"
#include "vi/procctl/procctl.h"
#include "vi/runtime/probe.h"

namespace vi::procctl {

using namespace detail;

const char* to_string(WatchStatus s) {
  switch (s) {
    case WatchStatus::Running: return "running";
    case WatchStatus::Exited: return "exited";
    case WatchStatus::TimedOut: return "timed_out";
    case WatchStatus::Cancelled: return "cancelled";
  }
  return "unknown";
}

// ---- ExitWatcher ------------------------------------------------------------------------------------------------
// Anti-cheat targets (PollToolhelp): BattlEye and EAC observe even limited handles (research digest), so no handle is
// held for the run. Each poll takes a Toolhelp snapshot (no handles) and, while the PID is still listed, opens a T1
// handle for an instant to compare create_time and to see whether the process object is already signalled (an exited
// process stays listed while anyone else still holds a handle to it).

ExitWatcher::ExitWatcher(ProcessIdentity target, WatchMode mode, std::chrono::milliseconds poll_interval)
    : target_(std::move(target)), mode_(mode), interval_(poll_interval) {
  if (interval_ < std::chrono::milliseconds(1)) interval_ = std::chrono::milliseconds(1);
  if (mode_ == WatchMode::WaitHandle) {
    auto h = open_process(target_, Tier::T1_QueryLimited);
    if (h) {
      handle_ = std::move(*h);
    } else {
      VI_WARN("ExitWatcher: T1 handle unavailable for pid %u (%s); polling Toolhelp instead", target_.pid,
              h.error().message.c_str());
    }
  }
}

ExitWatcher::~ExitWatcher() = default;

bool ExitWatcher::exited_by_toolhelp() {
  auto snap = snapshot_processes(SnapshotOptions{.query_details = false});
  if (!snap) return false;  // cannot tell: keep reporting Running, the next poll retries
  const ProcessInfo* entry = nullptr;
  for (const auto& p : *snap)
    if (p.identity.pid == target_.pid) entry = &p;
  if (!entry) return true;
  if (!target_.image_name.empty() && !iequals(entry->identity.image_name, target_.image_name)) return true;
  if (have_parent_ && entry->parent_pid != parent_pid_) return true;
  if (!have_parent_) {
    parent_pid_ = entry->parent_pid;
    have_parent_ = true;
  }
  if (target_.create_time == 0) return false;
  auto h = open_pid(target_.pid, Tier::T1_QueryLimited);  // closed at the end of this scope
  if (!h) return h.error().code == Errc::not_found;      // access denied: Toolhelp evidence only
  auto ct = create_time_of(h->get());
  if (ct && *ct != target_.create_time) return true;      // PID reused: the original is gone
  return process_exited(h->get());
}

WatchStatus ExitWatcher::poll() {
  ++polls_;
  if (handle_) return process_exited(handle_.get()) ? WatchStatus::Exited : WatchStatus::Running;
  return exited_by_toolhelp() ? WatchStatus::Exited : WatchStatus::Running;
}

WatchStatus ExitWatcher::wait(std::chrono::milliseconds timeout, std::stop_token stop) {
  using clock = std::chrono::steady_clock;
  const auto deadline = clock::now() + timeout;
  for (;;) {
    if (poll() == WatchStatus::Exited) return WatchStatus::Exited;
    if (stop.stop_requested()) return WatchStatus::Cancelled;
    const auto now = clock::now();
    if (now >= deadline) return WatchStatus::TimedOut;
    const auto next = std::min<clock::time_point>(now + interval_, deadline);
    while (clock::now() < next) {
      if (stop.stop_requested()) return WatchStatus::Cancelled;
      const auto slice = std::min<clock::duration>(std::chrono::milliseconds(20), next - clock::now());
      if (handle_) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(slice).count();
        if (WaitForSingleObject(handle_.get(), static_cast<DWORD>(std::max<long long>(ms, 1))) == WAIT_OBJECT_0)
          return WatchStatus::Exited;
      } else {
        std::this_thread::sleep_for(slice);
      }
    }
  }
}

// ---- Game Mode ----------------------------------------------------------------------------------------------------

json::Value to_json(const GameModeInfo& g) {
  json::Value v;
  json::Value a = json::Value::array();
  for (uint32_t id : g.allocated_cpu_sets) a.push(id);
  v["allocated_cpu_sets"] = a;
  json::Value t = json::Value::array();
  for (uint32_t id : g.allocated_to_target_cpu_sets) t.push(id);
  v["allocated_to_target_cpu_sets"] = t;
  v["effective_power_mode"] = g.effective_power_mode;
  if (g.effective_mode_is_game_mode) v["effective_mode_is_game_mode"] = *g.effective_mode_is_game_mode;
  return v;
}

std::expected<GameModeInfo, Error> query_game_mode(const ProcessIdentity& id) {
  GameModeInfo info;
  {
    auto h = open_process(id, Tier::T1_QueryLimited);
    if (!h) return std::unexpected(h.error());
    std::vector<std::byte> buf;
    ULONG needed = 0;
    bool ok = false;
    for (int attempt = 0; attempt < 4 && !ok; ++attempt) {
      if (GetSystemCpuSetInformation(buf.empty() ? nullptr : reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buf.data()),
                                     static_cast<ULONG>(buf.size()), &needed, h->get(), 0)) {
        buf.resize(needed);
        ok = true;
        break;
      }
      const DWORD err = GetLastError();
      if (err != ERROR_INSUFFICIENT_BUFFER || needed == 0)
        return std::unexpected(from_win32(err, "GetSystemCpuSetInformation"));
      buf.resize(needed);
    }
    if (!ok) return std::unexpected(make_error(Errc::win32, 0, "GetSystemCpuSetInformation: buffer kept growing"));
    // Variable-size records, bounds-checked (same walk as vi::runtime topology.cpp).
    constexpr size_t kHeader = offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet);
    size_t off = 0;
    while (off + kHeader <= buf.size()) {
      SYSTEM_CPU_SET_INFORMATION rec{};
      std::memcpy(&rec, buf.data() + off, kHeader);
      const size_t size = rec.Size;
      if (size < kHeader || size > buf.size() - off) break;
      if (rec.Type == CpuSetInformation &&
          size >= offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.AllocationTag) + sizeof(DWORD64)) {
        std::memcpy(&rec, buf.data() + off, std::min(size, sizeof rec));
        if (rec.CpuSet.AllFlags & SYSTEM_CPU_SET_INFORMATION_ALLOCATED) info.allocated_cpu_sets.push_back(rec.CpuSet.Id);
        if (rec.CpuSet.AllFlags & SYSTEM_CPU_SET_INFORMATION_ALLOCATED_TO_TARGET_PROCESS)
          info.allocated_to_target_cpu_sets.push_back(rec.CpuSet.Id);
      }
      off += size;
    }
  }  // T1 handle closed before the (slower) effective-mode probe
  const json::Value power = runtime::probe_power();
  if (const auto* m = power.find("effective_power_mode"); m && m->as_string()) {
    info.effective_power_mode = *m->as_string();
    info.effective_mode_is_game_mode = info.effective_power_mode == "game_mode";
  }
  return info;
}

// ---- foreground / close -------------------------------------------------------------------------------------------

std::optional<uint32_t> foreground_pid() {
  HWND w = GetForegroundWindow();
  if (!w) return std::nullopt;
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid == 0) return std::nullopt;
  return static_cast<uint32_t>(pid);
}

namespace {
struct CloseCtx {
  DWORD pid = 0;
  std::vector<HWND> windows;
};
BOOL CALLBACK collect_windows(HWND w, LPARAM lp) {
  auto* ctx = reinterpret_cast<CloseCtx*>(lp);
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid == ctx->pid) ctx->windows.push_back(w);
  return TRUE;
}
}  // namespace

std::expected<uint32_t, Error> request_close(const ProcessIdentity& id) {
  // Identity check through a T1 handle that stays open until the messages are posted: an open handle keeps the
  // process object, and so its PID, from being reused, so every window matched by PID below belongs to `id` and never
  // to an unrelated process that received the PID after a check-then-close (it is released when `pin` goes out of
  // scope, a few milliseconds later).
  auto pin = open_process(id, Tier::T1_QueryLimited);
  if (!pin) return std::unexpected(pin.error());
  CloseCtx ctx;
  ctx.pid = id.pid;
  EnumWindows(&collect_windows, reinterpret_cast<LPARAM>(&ctx));
  // The visible top-level windows are the ones a user would close; hidden helper windows (input-method windows and
  // the like) are posted to only when the process has no visible top-level window at all.
  std::vector<HWND> visible;
  for (HWND w : ctx.windows)
    if (IsWindowVisible(w)) visible.push_back(w);
  uint32_t posted = 0;
  for (HWND w : visible.empty() ? ctx.windows : visible)
    if (PostMessageW(w, WM_CLOSE, 0, 0)) ++posted;
  return posted;
}

}  // namespace vi::procctl
