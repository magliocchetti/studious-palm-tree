// vi::procctl BackgroundShaper: dry-run plan, journaled apply, restore (opt-in background de-prioritisation).
#include "vi/procctl/shaper.h"

#include <algorithm>
#include <memory>

#include "internal.h"
#include "vi/core/log.h"
#include "vi/core/undo_journal.h"
#include "vi/runtime/topology.h"

namespace vi::procctl {

using namespace detail;

namespace {

// System, shell and input processes (EcoQoS on input-method hosts can add input latency). Compared
// case-insensitively against the image name without ".exe". Anti-cheat, PresentMon* and vi_* are prefix rules in
// builtin_exclusion().
constexpr const wchar_t* kExact[] = {
    L"System", L"Registry", L"Memory Compression", L"MemCompression", L"Secure System", L"[System Process]",
    L"smss", L"csrss", L"wininit", L"winlogon", L"services", L"lsass", L"LsaIso", L"dwm", L"audiodg",
    L"fontdrvhost", L"explorer", L"sihost", L"ctfmon", L"TextInputHost", L"ShellExperienceHost",
    L"StartMenuExperienceHost", L"conhost", L"OpenConsole", L"WindowsTerminal"};

bool in_list(const std::vector<uint32_t>& pids, uint32_t pid) {
  return std::find(pids.begin(), pids.end(), pid) != pids.end();
}

// Two create_times prove "different process" / "parent started later" only when both are known.
bool known_and_later(uint64_t parent, uint64_t child) { return parent != 0 && child != 0 && parent > child; }

const ProcessInfo* find_pid(const std::vector<ProcessInfo>& snap, uint32_t pid) {
  for (const auto& p : snap)
    if (p.identity.pid == pid) return &p;
  return nullptr;
}

// Conservative parent chain of the snapshot entry `start` (nearest first).
std::vector<uint32_t> chain_from(const ProcessInfo* start, const std::vector<ProcessInfo>& snap) {
  std::vector<uint32_t> out;
  const ProcessInfo* cur = start;
  std::vector<uint32_t> seen{cur->identity.pid};
  while (cur->parent_pid != 0) {
    const ProcessInfo* parent = find_pid(snap, cur->parent_pid);
    if (!parent || in_list(seen, parent->identity.pid)) break;
    if (known_and_later(parent->identity.create_time, cur->identity.create_time)) break;  // parent PID reused
    out.push_back(parent->identity.pid);
    seen.push_back(parent->identity.pid);
    cur = parent;
  }
  return out;
}

}  // namespace

std::vector<uint32_t> exclusion_ancestors(const ProcessIdentity& id, const std::vector<ProcessInfo>& snapshot) {
  const ProcessInfo* self = find_pid(snapshot, id.pid);
  // The snapshot entry is another process only when both create_times are known and differ.
  if (!self || (id.create_time != 0 && self->identity.create_time != 0 && self->identity.create_time != id.create_time))
    return {};
  return chain_from(self, snapshot);
}

std::vector<uint32_t> exclusion_descendants(const ProcessIdentity& id, const std::vector<ProcessInfo>& snapshot) {
  std::vector<uint32_t> out;
  const ProcessInfo* self = find_pid(snapshot, id.pid);
  if (self && id.create_time != 0 && self->identity.create_time != 0 && self->identity.create_time != id.create_time)
    return out;  // `id` is no longer in the snapshot: it has no live descendants to protect
  for (const auto& p : snapshot) {
    if (p.identity.pid == id.pid) continue;
    if (in_list(chain_from(&p, snapshot), id.pid)) out.push_back(p.identity.pid);
  }
  return out;
}

namespace {

bool name_listed(const std::vector<std::wstring>& names, std::wstring_view image) {
  const std::wstring stem = strip_exe(image);
  return std::any_of(names.begin(), names.end(), [&](const std::wstring& n) { return iequals(strip_exe(n), stem); });
}

// TokenUser SID of a process, as a byte copy.
std::expected<std::vector<std::byte>, uint32_t> token_user_sid(HANDLE process) {
  HANDLE raw = nullptr;
  if (!OpenProcessToken(process, TOKEN_QUERY, &raw)) return std::unexpected(static_cast<uint32_t>(GetLastError()));
  UniqueHandle token(raw);
  DWORD size = 0;
  GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
  if (size == 0) return std::unexpected(static_cast<uint32_t>(GetLastError()));
  std::vector<std::byte> buf(size);
  if (!GetTokenInformation(token.get(), TokenUser, buf.data(), size, &size))
    return std::unexpected(static_cast<uint32_t>(GetLastError()));
  const auto* tu = reinterpret_cast<const TOKEN_USER*>(buf.data());
  const DWORD len = GetLengthSid(tu->User.Sid);
  std::vector<std::byte> sid(len);
  if (!CopySid(len, sid.data(), tu->User.Sid)) return std::unexpected(static_cast<uint32_t>(GetLastError()));
  return sid;
}

std::string reason_win32(const char* what, uint32_t err) {
  return std::string(what) + " (" + (err == ERROR_ACCESS_DENIED ? std::string("access denied") : "win32 " + std::to_string(err)) + ")";
}

// Same, for a procctl Error (pid_reused / not_found carry no Win32 code).
std::string reason_of(const char* what, const Error& e) {
  if (e.win32 != 0 || e.code == Errc::access_denied) return reason_win32(what, e.win32 ? e.win32 : ERROR_ACCESS_DENIED);
  return std::string(what) + " (" + to_string(e.code) + ")";
}

// The fields the shaper changes on a process whose CURRENT state is `now` (only those that differ from it):
//   EcoQoS: ControlMask |= EXECUTION_SPEED and StateMask |= EXECUTION_SPEED (the timer-resolution bits are kept);
//   default CPU sets = `eff_ids` (the efficiency class) when given;
//   BELOW_NORMAL priority only from NORMAL (a process the owner raised or lowered is left alone);
//   MEMORY_PRIORITY_LOW only when the current memory priority is higher.
// plan() derives the intended changes from the state it read; apply() derives them again from the state it reads just
// before the change, so a precondition that stopped holding in between drops that field instead of overriding it.
ProcessState shaping_changes(const ProcessState& now, bool eco_qos, const std::vector<uint32_t>* eff_ids,
                             bool below_normal, bool low_memory) {
  ProcessState c;
  if (eco_qos && now.power_throttling) {
    runtime::PowerThrottlingState s = *now.power_throttling;
    s.control_mask |= PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    s.state_mask |= PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    if (s.control_mask != now.power_throttling->control_mask || s.state_mask != now.power_throttling->state_mask) {
      if (s.version == 0) s.version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
      c.power_throttling = s;
    }
  }
  if (eff_ids && !eff_ids->empty() && now.default_cpu_sets && *now.default_cpu_sets != *eff_ids)
    c.default_cpu_sets = *eff_ids;
  if (below_normal && now.priority_class == static_cast<uint32_t>(NORMAL_PRIORITY_CLASS))
    c.priority_class = static_cast<uint32_t>(BELOW_NORMAL_PRIORITY_CLASS);
  if (low_memory && now.memory_priority && *now.memory_priority > runtime::kMemoryPriorityLow)
    c.memory_priority = runtime::kMemoryPriorityLow;
  return c;
}

}  // namespace

std::optional<std::string> builtin_exclusion(std::wstring_view image_name) {
  const std::wstring stem = strip_exe(image_name);
  if (iequals(stem, L"start_protected_game") || istarts_with(stem, L"BEService") || istarts_with(stem, L"EasyAntiCheat"))
    return "anti-cheat";
  if (istarts_with(stem, L"PresentMon")) return "PresentMon";
  if (istarts_with(stem, L"vi_")) return "vi_* tool";
  for (const wchar_t* n : kExact)
    if (iequals(stem, n)) return "system/shell/input process";
  return std::nullopt;
}

ShapePlan BackgroundShaper::plan(const ProcessIdentity& target, const ShaperConfig& cfg) const {
  ShapePlan plan;
  plan.target = target;
  // Toolhelp only (query_details = false): NO handle is opened while the exclusion lists are built, so the target, its
  // launcher chain, its helpers and every name-excluded process (anti-cheat services included) are never opened at
  // all, not even with T1 — BattlEye and EAC observe limited handles too (research digest, process-control section).
  // Handles are opened only to the candidates that survive every PID / tree / name exclusion. The chains below are
  // the conservative ones (unknown create_times never break a link), so the missing details can only widen the
  // exclusion list, never shrink it.
  auto snap = snapshot_processes(SnapshotOptions{.query_details = false});
  if (!snap) {
    VI_WARN("BackgroundShaper: process snapshot failed: %s", snap.error().message.c_str());
    return plan;
  }
  const uint32_t self_pid = GetCurrentProcessId();
  ProcessIdentity self;
  self.pid = self_pid;
  if (auto me = identify(self_pid)) self = *me;
  const std::vector<uint32_t> own_anc = exclusion_ancestors(self, *snap);
  const std::vector<uint32_t> own_desc = exclusion_descendants(self, *snap);
  const std::vector<uint32_t> tgt_anc = exclusion_ancestors(target, *snap);
  const std::vector<uint32_t> tgt_desc = exclusion_descendants(target, *snap);
  DWORD own_session = 0;
  const bool own_session_known = ProcessIdToSessionId(self_pid, &own_session) != FALSE;
  auto own_sid = token_user_sid(GetCurrentProcess());
  if (!own_session_known || !own_sid) {
    VI_WARN("BackgroundShaper: own session / token user unreadable: nothing can be shaped");
    return plan;
  }

  std::vector<uint32_t> eff_ids;
  try {
    eff_ids = runtime::system_topology().efficiency_class().cpu_set_ids;
    std::sort(eff_ids.begin(), eff_ids.end());
  } catch (const std::exception& e) {
    VI_WARN("BackgroundShaper: topology unavailable (%s): CPU sets are not shaped", e.what());
  }

  for (const ProcessInfo& p : *snap) {
    const ProcessIdentity& id = p.identity;
    if (cfg.allow_pids && std::find(cfg.allow_pids->begin(), cfg.allow_pids->end(), id.pid) == cfg.allow_pids->end()) {
      ++plan.not_allow_listed;
      continue;
    }
    auto exclude = [&](std::string reason) { plan.excluded.push_back({id.pid, id.image_name, std::move(reason)}); };
    if (id.pid == 0 || id.pid == 4) { exclude("system process"); continue; }
    if (id.pid == self_pid) { exclude("own process"); continue; }
    if (id.pid == target.pid) { exclude("target"); continue; }
    if (in_list(own_anc, id.pid)) { exclude("ancestor of this process (console / launcher chain)"); continue; }
    if (!cfg.allow_own_descendants && in_list(own_desc, id.pid)) { exclude("descendant of this process"); continue; }
    if (in_list(tgt_anc, id.pid)) { exclude("ancestor of target (launcher chain)"); continue; }
    if (in_list(tgt_desc, id.pid)) { exclude("descendant of target"); continue; }
    if (auto r = builtin_exclusion(id.image_name)) { exclude(*r); continue; }
    if (name_listed(cfg.launcher_images, id.image_name)) { exclude("launcher image"); continue; }
    if (name_listed(cfg.extra_exclusions, id.image_name)) { exclude("configured exclusion"); continue; }
    // A candidate. First handle it ever gets: T1, to learn its create_time and token user (T1 is enough for
    // GetProcessTimes and OpenProcessToken, MS Learn), closed again before anything else.
    ProcessIdentity cand = id;
    {
      auto t1 = open_pid(id.pid, Tier::T1_QueryLimited);
      if (!t1) { exclude(reason_of("not queryable", t1.error())); continue; }
      auto ct = create_time_of(t1->get());
      if (!ct) { exclude(reason_of("not queryable", ct.error())); continue; }
      if (process_exited(t1->get())) { exclude("exited"); continue; }
      cand.create_time = *ct;
      auto sid = token_user_sid(t1->get());
      if (!sid) { exclude(reason_win32("token unreadable", sid.error())); continue; }
      if (sid->size() != own_sid->size() ||
          !EqualSid(reinterpret_cast<PSID>(sid->data()), reinterpret_cast<PSID>(own_sid->data()))) {
        exclude("other user");
        continue;
      }
    }
    DWORD session = 0;
    if (!ProcessIdToSessionId(id.pid, &session)) { exclude(reason_win32("session unknown", GetLastError())); continue; }
    if (session != own_session) { exclude("other session"); continue; }

    // Would the change be allowed? Open T3 (create_time verified through the new handle) and close it at once: no
    // state is changed; the current state is read through it.
    auto t3 = open_process(cand, Tier::T3_SetInformation);
    if (!t3) { exclude(reason_of("not shapeable", t3.error())); continue; }
    ShapeEntry e;
    e.identity = cand;
    e.before = read_state(t3->get());
    t3->reset();
    e.intended = shaping_changes(e.before, cfg.eco_qos, cfg.efficiency_cpu_sets ? &eff_ids : nullptr,
                                 cfg.below_normal_priority, cfg.low_memory_priority);
    if (state_empty(e.intended)) { exclude("nothing to change"); continue; }
    plan.entries.push_back(std::move(e));
  }
  return plan;
}

std::vector<ShapeApplied> BackgroundShaper::apply(const ShapePlan& plan) {
  std::vector<ShapeApplied> out;
  for (const ShapeEntry& e : plan.entries) {
    ShapeApplied a;
    a.identity = e.identity;
    auto h = open_process(e.identity, Tier::T3_SetInformation);  // create_time verified through the new handle
    if (!h) {
      a.error = h.error();
      out.push_back(std::move(a));
      continue;
    }
    const ProcessState now = read_state(h->get());
    const ProcessState& planned = e.intended;
    if ((planned.priority_class && !now.priority_class) || (planned.default_cpu_sets && !now.default_cpu_sets) ||
        (planned.power_throttling && !now.power_throttling) || (planned.memory_priority && !now.memory_priority)) {
      a.error = make_error(Errc::win32, 0, "current state unreadable: refusing to change what could not be restored");
      out.push_back(std::move(a));
      continue;
    }
    // Re-derived from the state read just now (a timer-resolution bit set since plan() is kept; a precondition that
    // stopped holding drops its field).
    const ProcessState target =
        shaping_changes(now, planned.power_throttling.has_value(),
                        planned.default_cpu_sets ? &*planned.default_cpu_sets : nullptr,
                        planned.priority_class.has_value(), planned.memory_priority.has_value());
    a.before = project(now, target);
    if (state_empty(target)) {  // nothing left to change: no journal record, no error
      out.push_back(std::move(a));
      continue;
    }
    // Journal FIRST, keyed by pid + create_time.
    auto rec = journal_.record(kJournalKindProcessState, identity_key(e.identity),
                               journal_before(e.identity, Tier::T3_SetInformation, a.before), to_json(target));
    if (!rec) {
      a.error = make_error(Errc::journal, 0, "undo journal record failed (nothing changed): " + rec.error());
      out.push_back(std::move(a));
      continue;
    }
    a.journal_id = *rec;
    const StateWrite w = write_state(h->get(), target);
    a.achieved = project(read_state(h->get()), target);
    if (!w.ok() && same_values(a.achieved, a.before)) {
      // Nothing changed: close the record so restore never retries a write that cannot succeed.
      if (auto m = journal_.mark_restored(*a.journal_id); m) a.journal_id.reset();
    }
    if (!w.ok()) {
      const uint32_t err = w.priority_class_error   ? w.priority_class_error
                           : w.default_cpu_sets_error ? w.default_cpu_sets_error
                           : w.power_throttling_error ? w.power_throttling_error
                                                      : w.memory_priority_error;
      a.error = from_win32(err, "shape pid " + std::to_string(e.identity.pid));
    } else if (!same_values(a.achieved, target)) {
      a.error = make_error(Errc::win32, 0, "read-back differs from the plan");
    }
    applied_.push_back(a);
    out.push_back(std::move(a));
  }
  return out;
}

std::vector<ShapeRestored> BackgroundShaper::restore() {
  std::vector<ShapeRestored> out;
  const std::vector<JournalEntry> pending = journal_.pending();
  std::vector<ShapeApplied> keep;
  for (auto it = applied_.rbegin(); it != applied_.rend(); ++it) {
    ShapeRestored r;
    r.identity = it->identity;
    if (!it->journal_id) continue;
    const auto entry = std::find_if(pending.begin(), pending.end(), [&](const JournalEntry& e) { return e.id == *it->journal_id; });
    if (entry == pending.end()) {  // already restored (e.g. by restore_all())
      out.push_back(std::move(r));
      continue;
    }
    auto res = restore_process_state(*entry);
    if (!res) {
      r.error = res.error();
      keep.insert(keep.begin(), *it);
    } else {
      r.outcome = *res;
      if (auto m = journal_.mark_restored(entry->id); !m)
        r.error = make_error(Errc::journal, 0, "restored, but marking the journal failed: " + m.error());
    }
    out.push_back(std::move(r));
  }
  applied_ = std::move(keep);
  return out;
}

json::Value to_json(const ShapePlan& p) {
  json::Value v;
  v["target"] = to_json(p.target);
  json::Value entries = json::Value::array();
  for (const auto& e : p.entries) {
    json::Value o;
    o["identity"] = to_json(e.identity);
    o["before"] = to_json(e.before);
    o["intended"] = to_json(e.intended);
    entries.push(o);
  }
  v["entries"] = entries;
  json::Value excluded = json::Value::array();
  for (const auto& x : p.excluded) {
    json::Value o;
    o["pid"] = x.pid;
    o["image"] = to_utf8(x.image_name);
    o["reason"] = x.reason;
    excluded.push(o);
  }
  v["excluded"] = excluded;
  v["not_allow_listed"] = p.not_allow_listed;
  return v;
}

std::string describe(const ShapePlan& p) {
  std::string out;
  for (const auto& e : p.entries) {
    out += "pid " + std::to_string(e.identity.pid) + " " + to_utf8(e.identity.image_name) + ":";
    if (e.intended.power_throttling && e.before.power_throttling)
      out += " qos " + qos_name(*e.before.power_throttling) + " -> " + qos_name(*e.intended.power_throttling) + ";";
    if (e.intended.default_cpu_sets) {
      auto list = [](const std::vector<uint32_t>& ids) {
        std::string s = "[";
        for (size_t i = 0; i < ids.size(); ++i) s += (i ? "," : "") + std::to_string(ids[i]);
        return s + "]";
      };
      out += " cpu_sets " + (e.before.default_cpu_sets ? list(*e.before.default_cpu_sets) : std::string("?")) + " -> " +
             list(*e.intended.default_cpu_sets) + ";";
    }
    if (e.intended.priority_class)
      out += " priority_class " + std::to_string(e.before.priority_class.value_or(0)) + " -> " +
             std::to_string(*e.intended.priority_class) + " (below_normal);";
    if (e.intended.memory_priority)
      out += " memory_priority " + std::to_string(e.before.memory_priority.value_or(0)) + " -> " +
             std::to_string(*e.intended.memory_priority) + ";";
    out += '\n';
  }
  if (p.entries.empty()) out = "background shaping: nothing to change\n";
  return out;
}

}  // namespace vi::procctl
