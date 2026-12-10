// vi::procctl core: errors, tiers, identity, Toolhelp enumeration, ancestor chains, process state (read side).
#include "vi/procctl/procctl.h"

#include <tlhelp32.h>

#include <algorithm>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "internal.h"
#include "vi/core/log.h"

namespace vi::procctl {

// The forbidden-rights list must keep matching the SDK constants it is built from (winnt.h:13874-13887).
static_assert(kForbiddenAccess == (0x0010u | 0x0020u | 0x0008u | 0x0002u | 0x0040u | 0x0800u));
static_assert(access_mask(Tier::T1_QueryLimited) == (0x1000u | 0x00100000u));
static_assert(access_mask(Tier::T2_SetLimited) == (0x1000u | 0x00100000u | 0x2000u));
static_assert(access_mask(Tier::T3_SetInformation) == (0x1000u | 0x00100000u | 0x2000u | 0x0200u));

const char* to_string(Errc e) {
  switch (e) {
    case Errc::ok: return "ok";
    case Errc::win32: return "win32";
    case Errc::access_denied: return "access_denied";
    case Errc::not_found: return "not_found";
    case Errc::pid_reused: return "pid_reused";
    case Errc::invalid_request: return "invalid_request";
    case Errc::tier_cap: return "tier_cap";
    case Errc::journal: return "journal";
    case Errc::timeout: return "timeout";
    case Errc::cancelled: return "cancelled";
    case Errc::refused: return "refused";
  }
  return "unknown";
}

std::string to_string(const Error& e) { return std::string(to_string(e.code)) + ": " + e.message; }

const char* to_string(Tier t) {
  switch (t) {
    case Tier::T0_NoHandle: return "T0";
    case Tier::T1_QueryLimited: return "T1";
    case Tier::T2_SetLimited: return "T2";
    case Tier::T3_SetInformation: return "T3";
  }
  return "T?";
}

const char* to_string(RestoreOutcome o) {
  switch (o) {
    case RestoreOutcome::Restored: return "restored";
    case RestoreOutcome::SkippedExited: return "skipped_exited";
    case RestoreOutcome::SkippedPidReused: return "skipped_pid_reused";
  }
  return "unknown";
}

// ---- detail -----------------------------------------------------------------------------------------------------
namespace detail {

Error make_error(Errc code, uint32_t win32, std::string message) { return Error{code, win32, std::move(message)}; }

Error from_win32(uint32_t err, std::string_view what) {
  const Errc code = err == ERROR_ACCESS_DENIED ? Errc::access_denied : Errc::win32;
  return make_error(code, err, std::string(what) + ": " + win32_error_string(err));
}

std::expected<UniqueHandle, Error> open_pid(uint32_t pid, Tier tier) {
  const DWORD mask = access_mask(tier);
  if (mask == 0) return std::unexpected(make_error(Errc::invalid_request, 0, "open_process: tier T0 opens no handle"));
  // Defence in depth: access_mask() is static_assert'ed above, but keep the runtime refusal next to the only call.
  if ((mask & kForbiddenAccess) != 0) return std::unexpected(make_error(Errc::refused, 0, "forbidden access right"));
  HANDLE h = OpenProcess(mask, FALSE, pid);
  if (!h) {
    const DWORD err = GetLastError();
    Error e = from_win32(err, std::string("OpenProcess(") + to_string(tier) + ")");
    // OpenProcess reports a PID that names no process with ERROR_INVALID_PARAMETER (only this call is mapped so: the
    // same code from a setter means a bad argument, not an exited process).
    if (err == ERROR_INVALID_PARAMETER) e.code = Errc::not_found;
    return std::unexpected(std::move(e));
  }
  return UniqueHandle(h);
}

std::expected<uint64_t, Error> create_time_of(HANDLE process) {
  FILETIME c{}, e{}, k{}, u{};
  if (!GetProcessTimes(process, &c, &e, &k, &u)) return std::unexpected(from_win32(GetLastError(), "GetProcessTimes"));
  return filetime_u64(c);
}

std::wstring image_path_of(HANDLE process, uint32_t* win32_error) {
  std::wstring buf(1024, L'\0');
  for (int attempt = 0; attempt < 3; ++attempt) {
    DWORD size = static_cast<DWORD>(buf.size());
    if (QueryFullProcessImageNameW(process, 0, buf.data(), &size)) {
      buf.resize(size);
      if (win32_error) *win32_error = 0;
      return buf;
    }
    const DWORD err = GetLastError();
    if (err != ERROR_INSUFFICIENT_BUFFER) {
      if (win32_error) *win32_error = err;
      return {};
    }
    buf.assign(buf.size() * 4, L'\0');
  }
  if (win32_error) *win32_error = ERROR_INSUFFICIENT_BUFFER;
  return {};
}

bool process_exited(HANDLE process) { return WaitForSingleObject(process, 0) == WAIT_OBJECT_0; }

Error verify_identity(HANDLE process, const ProcessIdentity& id) {
  if (id.create_time == 0)
    return make_error(Errc::invalid_request, 0, "identity has no create_time: PID reuse cannot be detected");
  auto ct = create_time_of(process);
  if (!ct) return ct.error();
  if (*ct != id.create_time)
    return make_error(Errc::pid_reused, 0,
                      "pid " + std::to_string(id.pid) + " now belongs to another process (create_time " +
                          std::to_string(*ct) + " != " + std::to_string(id.create_time) + ")");
  if (process_exited(process)) return make_error(Errc::not_found, 0, "pid " + std::to_string(id.pid) + " has exited");
  return {};
}

std::wstring file_name_of(std::wstring_view path) {
  const size_t slash = path.find_last_of(L"\\/");
  return std::wstring(slash == std::wstring_view::npos ? path : path.substr(slash + 1));
}

bool iequals(std::wstring_view a, std::wstring_view b) {
  if (a.size() != b.size()) return false;
  if (a.empty()) return true;
  return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
         CSTR_EQUAL;
}

bool istarts_with(std::wstring_view s, std::wstring_view prefix) {
  return s.size() >= prefix.size() && iequals(s.substr(0, prefix.size()), prefix);
}

std::wstring strip_exe(std::wstring_view name) {
  if (name.size() > 4 && iequals(name.substr(name.size() - 4), L".exe")) return std::wstring(name.substr(0, name.size() - 4));
  return std::wstring(name);
}

ProcessState read_state(HANDLE process) {
  ProcessState s;
  uint32_t err = 0;
  s.priority_class = runtime::get_priority_class(process, &err);
  s.priority_class_error = err;
  s.default_cpu_sets = runtime::get_process_default_cpu_sets(process, &err);
  s.default_cpu_sets_error = err;
  if (s.default_cpu_sets) std::sort(s.default_cpu_sets->begin(), s.default_cpu_sets->end());
  s.power_throttling = runtime::get_process_power_throttling(process, &err);
  s.power_throttling_error = err;
  s.memory_priority = runtime::get_process_memory_priority(process, &err);
  s.memory_priority_error = err;
  return s;
}

StateWrite write_state(HANDLE process, const ProcessState& t) {
  StateWrite w;
  uint32_t err = 0;
  if (t.default_cpu_sets) {
    if (!runtime::set_process_default_cpu_sets(*t.default_cpu_sets, process, &err)) w.default_cpu_sets_error = err;
  }
  if (t.priority_class) {
    if (!runtime::set_priority_class(*t.priority_class, process, &err)) w.priority_class_error = err;
  }
  if (t.power_throttling) {
    if (!runtime::set_process_power_throttling_state(process, *t.power_throttling, &err)) w.power_throttling_error = err;
  }
  if (t.memory_priority) {
    if (!runtime::set_process_memory_priority(*t.memory_priority, process, &err)) w.memory_priority_error = err;
  }
  return w;
}

bool state_empty(const ProcessState& s) {
  return !s.priority_class && !s.default_cpu_sets && !s.power_throttling && !s.memory_priority;
}

Tier required_tier(const ProcessState& s) {
  if (s.priority_class || s.power_throttling || s.memory_priority) return Tier::T3_SetInformation;
  if (s.default_cpu_sets) return Tier::T2_SetLimited;
  return Tier::T0_NoHandle;
}

ProcessState project(const ProcessState& full, const ProcessState& mask) {
  ProcessState p;
  if (mask.priority_class) p.priority_class = full.priority_class;
  if (mask.default_cpu_sets) p.default_cpu_sets = full.default_cpu_sets;
  if (mask.power_throttling) p.power_throttling = full.power_throttling;
  if (mask.memory_priority) p.memory_priority = full.memory_priority;
  return p;
}

json::Value journal_before(const ProcessIdentity& id, Tier max_tier, const ProcessState& before_subset) {
  json::Value v;
  v["pid"] = id.pid;
  v["create_time"] = id.create_time;
  v["image"] = to_utf8(id.image_name);
  v["max_tier"] = static_cast<int>(max_tier);
  v["state"] = to_json(before_subset);
  return v;
}

std::string qos_name(const runtime::PowerThrottlingState& s) {
  if (!(s.control_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED)) return "system";
  return (s.state_mask & PROCESS_POWER_THROTTLING_EXECUTION_SPEED) ? "eco" : "high";
}

std::string timer_name(const runtime::PowerThrottlingState& s) {
  if (!(s.control_mask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION)) return "system_managed";
  return (s.state_mask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION) ? "allow_ignore" : "always_honor";
}

}  // namespace detail

using namespace detail;

// ---- identity ---------------------------------------------------------------------------------------------------

json::Value to_json(const ProcessIdentity& id) {
  json::Value v;
  v["pid"] = id.pid;
  v["image"] = to_utf8(id.image_name);
  v["create_time"] = id.create_time;
  return v;
}

std::string identity_key(const ProcessIdentity& id) {
  return "pid:" + std::to_string(id.pid) + ":" + std::to_string(id.create_time);
}

std::expected<ProcessIdentity, Error> identify(uint32_t pid) {
  auto h = open_pid(pid, Tier::T1_QueryLimited);
  if (!h) return std::unexpected(h.error());
  ProcessIdentity id;
  id.pid = pid;
  auto ct = create_time_of(h->get());
  if (!ct) return std::unexpected(ct.error());
  id.create_time = *ct;
  if (process_exited(h->get())) return std::unexpected(make_error(Errc::not_found, 0, "pid " + std::to_string(pid) + " has exited"));
  uint32_t err = 0;
  id.image_path = image_path_of(h->get(), &err);
  id.image_name = file_name_of(id.image_path);
  return id;
}

std::expected<UniqueHandle, Error> open_process(const ProcessIdentity& id, Tier tier) {
  if (tier == Tier::T0_NoHandle) return std::unexpected(make_error(Errc::invalid_request, 0, "tier T0 opens no handle"));
  if (id.create_time == 0)
    return std::unexpected(make_error(Errc::invalid_request, 0, "identity has no create_time: PID reuse cannot be detected"));
  auto h = open_pid(id.pid, tier);
  if (!h) return h;
  if (Error e = verify_identity(h->get(), id); e.failed()) return std::unexpected(e);
  return h;
}

// ---- enumeration ------------------------------------------------------------------------------------------------

std::expected<std::vector<ProcessInfo>, Error> snapshot_processes(const SnapshotOptions& options) {
  UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  if (!snap) return std::unexpected(from_win32(GetLastError(), "CreateToolhelp32Snapshot"));
  std::vector<ProcessInfo> out;
  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof pe;
  if (!Process32FirstW(snap.get(), &pe)) {
    const DWORD err = GetLastError();
    if (err == ERROR_NO_MORE_FILES) return out;
    return std::unexpected(from_win32(err, "Process32FirstW"));
  }
  do {
    ProcessInfo info;
    info.identity.pid = pe.th32ProcessID;
    info.parent_pid = pe.th32ParentProcessID;
    info.identity.image_name = pe.szExeFile;
    const bool wanted = !options.detail_pids || std::find(options.detail_pids->begin(), options.detail_pids->end(),
                                                          pe.th32ProcessID) != options.detail_pids->end();
    if (options.query_details && wanted && pe.th32ProcessID != 0) {
      auto h = open_pid(pe.th32ProcessID, Tier::T1_QueryLimited);
      if (h) {
        if (auto ct = create_time_of(h->get())) {
          info.identity.create_time = *ct;
        } else {
          info.query_error = ct.error().win32;
        }
        uint32_t err = 0;
        info.identity.image_path = image_path_of(h->get(), &err);
      } else {
        info.query_error = h.error().win32 ? h.error().win32 : ERROR_ACCESS_DENIED;
      }
    }
    out.push_back(std::move(info));
    pe.dwSize = sizeof pe;
  } while (Process32NextW(snap.get(), &pe));
  return out;
}

namespace {

using PidMap = std::unordered_map<uint32_t, const ProcessInfo*>;

PidMap index_by_pid(const std::vector<ProcessInfo>& snapshot) {
  PidMap m;
  m.reserve(snapshot.size());
  for (const auto& p : snapshot) m.emplace(p.identity.pid, &p);
  return m;
}

std::vector<ProcessIdentity> ancestors_indexed(const ProcessIdentity& id, const PidMap& by_pid) {
  std::vector<ProcessIdentity> out;
  auto self = by_pid.find(id.pid);
  if (self == by_pid.end()) return out;
  // The snapshot entry must be the same process as `id` (its PID could have been reused since).
  if (id.create_time == 0 || self->second->identity.create_time != id.create_time) return out;
  const ProcessInfo* cur = self->second;
  std::unordered_set<uint32_t> seen{cur->identity.pid};
  while (cur->parent_pid != 0) {
    auto it = by_pid.find(cur->parent_pid);
    if (it == by_pid.end()) break;
    const ProcessInfo* parent = it->second;
    if (!seen.insert(parent->identity.pid).second) break;  // cycle
    // A parent that started AFTER the child cannot be its parent: the parent PID was reused. Creation times come
    // from the system clock, so a parent and a child created within one clock update can carry equal values; equal
    // is therefore accepted.
    if (parent->identity.create_time == 0 || cur->identity.create_time == 0 ||
        parent->identity.create_time > cur->identity.create_time)
      break;
    out.push_back(parent->identity);
    cur = parent;
  }
  return out;
}

}  // namespace

std::vector<ProcessIdentity> ancestors(const ProcessIdentity& id, const std::vector<ProcessInfo>& snapshot) {
  return ancestors_indexed(id, index_by_pid(snapshot));
}

std::expected<std::vector<ProcessIdentity>, Error> ancestors(const ProcessIdentity& id) {
  // Pass 1, Toolhelp only (no handle): the candidate chain from th32ParentProcessID links. Pass 2 opens T1 only for
  // those PIDs, so validating the chain never touches an unrelated process (e.g. an anti-cheat service). A chain that
  // changed in between simply stops at the first entry without details.
  auto plain = snapshot_processes(SnapshotOptions{.query_details = false});
  if (!plain) return std::unexpected(plain.error());
  const PidMap by_pid = index_by_pid(*plain);
  std::vector<uint32_t> chain{id.pid};
  for (auto it = by_pid.find(id.pid); it != by_pid.end() && it->second->parent_pid != 0;) {
    const uint32_t parent = it->second->parent_pid;
    if (std::find(chain.begin(), chain.end(), parent) != chain.end()) break;  // cycle
    chain.push_back(parent);
    it = by_pid.find(parent);
  }
  auto snap = snapshot_processes(SnapshotOptions{.query_details = true, .detail_pids = std::move(chain)});
  if (!snap) return std::unexpected(snap.error());
  return ancestors(id, *snap);
}

std::vector<ProcessIdentity> descendants(const ProcessIdentity& id, const std::vector<ProcessInfo>& snapshot) {
  std::vector<ProcessIdentity> out;
  if (id.create_time == 0) return out;
  const PidMap by_pid = index_by_pid(snapshot);
  for (const auto& p : snapshot) {
    if (p.identity.pid == id.pid || p.identity.create_time == 0) continue;
    for (const auto& a : ancestors_indexed(p.identity, by_pid)) {
      if (a.pid == id.pid && a.create_time == id.create_time) {
        out.push_back(p.identity);
        break;
      }
    }
  }
  return out;
}

Matcher match_image_name(std::wstring image_name) {
  return [name = std::move(image_name)](const ProcessInfo& p) { return iequals(p.identity.image_name, name); };
}

std::expected<ProcessIdentity, Error> wait_for_process(const Matcher& matcher, std::chrono::milliseconds timeout,
                                                       std::chrono::milliseconds poll, std::stop_token stop) {
  using clock = std::chrono::steady_clock;
  const auto deadline = clock::now() + timeout;
  if (poll < std::chrono::milliseconds(1)) poll = std::chrono::milliseconds(1);
  for (;;) {
    auto snap = snapshot_processes(SnapshotOptions{.query_details = false});
    if (!snap) return std::unexpected(snap.error());
    for (const auto& p : *snap) {
      if (p.identity.pid == 0 || !matcher(p)) continue;
      auto id = identify(p.identity.pid);
      if (id) {
        if (id->image_name.empty()) id->image_name = p.identity.image_name;
        return *id;
      }
      // Exited between the snapshot and the open, or not queryable: keep polling.
    }
    const auto next = std::min(clock::now() + poll, deadline);
    while (clock::now() < next) {
      if (stop.stop_requested()) return std::unexpected(make_error(Errc::cancelled, 0, "wait_for_process cancelled"));
      std::this_thread::sleep_for(std::min<clock::duration>(std::chrono::milliseconds(10), next - clock::now()));
    }
    if (stop.stop_requested()) return std::unexpected(make_error(Errc::cancelled, 0, "wait_for_process cancelled"));
    if (clock::now() >= deadline) return std::unexpected(make_error(Errc::timeout, ERROR_TIMEOUT, "wait_for_process timed out"));
  }
}

// ---- state ------------------------------------------------------------------------------------------------------

bool same_values(const ProcessState& a, const ProcessState& b) {
  auto pt_eq = [](const std::optional<runtime::PowerThrottlingState>& x,
                  const std::optional<runtime::PowerThrottlingState>& y) {
    if (x.has_value() != y.has_value()) return false;
    if (!x) return true;
    return x->control_mask == y->control_mask && x->state_mask == y->state_mask;
  };
  return a.priority_class == b.priority_class && a.default_cpu_sets == b.default_cpu_sets &&
         pt_eq(a.power_throttling, b.power_throttling) && a.memory_priority == b.memory_priority;
}

json::Value to_json(const ProcessState& s) {
  json::Value v = json::Value::object();
  if (s.priority_class) v["priority_class"] = *s.priority_class;
  if (s.default_cpu_sets) {
    json::Value a = json::Value::array();
    for (uint32_t id : *s.default_cpu_sets) a.push(id);
    v["default_cpu_sets"] = a;
  }
  if (s.power_throttling) {
    json::Value p;
    p["version"] = s.power_throttling->version;
    p["control_mask"] = s.power_throttling->control_mask;
    p["state_mask"] = s.power_throttling->state_mask;
    v["power_throttling"] = p;
  }
  if (s.memory_priority) v["memory_priority"] = *s.memory_priority;
  json::Value errors = json::Value::object();
  if (s.priority_class_error) errors["priority_class"] = s.priority_class_error;
  if (s.default_cpu_sets_error) errors["default_cpu_sets"] = s.default_cpu_sets_error;
  if (s.power_throttling_error) errors["power_throttling"] = s.power_throttling_error;
  if (s.memory_priority_error) errors["memory_priority"] = s.memory_priority_error;
  if (!errors.as_object()->empty()) v["errors"] = errors;
  return v;
}

std::optional<ProcessState> state_from_json(const json::Value& v) {
  if (!v.is_object()) return std::nullopt;
  ProcessState s;
  auto u32 = [](const json::Value* x) -> std::optional<uint32_t> {
    if (!x) return std::nullopt;
    auto u = x->as_uint64();
    if (!u || *u > 0xFFFFFFFFull) return std::nullopt;
    return static_cast<uint32_t>(*u);
  };
  if (const auto* p = v.find("priority_class")) {
    s.priority_class = u32(p);
    if (!s.priority_class) return std::nullopt;
  }
  if (const auto* c = v.find("default_cpu_sets")) {
    const auto* arr = c->as_array();
    if (!arr) return std::nullopt;
    std::vector<uint32_t> ids;
    for (const auto& e : *arr) {
      auto id = u32(&e);
      if (!id) return std::nullopt;
      ids.push_back(*id);
    }
    s.default_cpu_sets = std::move(ids);
  }
  if (const auto* p = v.find("power_throttling")) {
    auto ver = u32(p->find("version"));
    auto cm = u32(p->find("control_mask"));
    auto sm = u32(p->find("state_mask"));
    if (!ver || !cm || !sm) return std::nullopt;
    s.power_throttling = runtime::PowerThrottlingState{*ver, *cm, *sm};
  }
  if (const auto* m = v.find("memory_priority")) {
    s.memory_priority = u32(m);
    if (!s.memory_priority) return std::nullopt;
  }
  if (const auto* e = v.find("errors"); e && e->is_object()) {
    s.priority_class_error = u32(e->find("priority_class")).value_or(0);
    s.default_cpu_sets_error = u32(e->find("default_cpu_sets")).value_or(0);
    s.power_throttling_error = u32(e->find("power_throttling")).value_or(0);
    s.memory_priority_error = u32(e->find("memory_priority")).value_or(0);
  }
  return s;
}

std::expected<ProcessState, Error> query_state(const ProcessIdentity& id) {
  auto h = open_process(id, Tier::T1_QueryLimited);
  if (!h) return std::unexpected(h.error());
  return read_state(h->get());  // the T1 handle closes when `h` goes out of scope
}

}  // namespace vi::procctl
