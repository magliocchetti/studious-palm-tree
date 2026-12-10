// vi::procctl knobs: request validation, tiered apply with read-back, journaled restore.
#include <algorithm>

#include "internal.h"
#include "vi/core/log.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/procctl.h"
#include "vi/runtime/topology.h"

namespace vi::procctl {

using namespace detail;

const char* to_string(CpuSetChoice c) {
  switch (c) {
    case CpuSetChoice::Unset: return "unset";
    case CpuSetChoice::POnly: return "p_only";
    case CpuSetChoice::EOnly: return "e_only";
    case CpuSetChoice::All: return "all";
    case CpuSetChoice::ExplicitIds: return "explicit_ids";
  }
  return "unknown";
}

const char* to_string(PriorityChoice c) {
  switch (c) {
    case PriorityChoice::Normal: return "normal";
    case PriorityChoice::AboveNormal: return "above_normal";
    case PriorityChoice::High: return "high";
  }
  return "unknown";
}

const char* to_string(QosChoice c) {
  switch (c) {
    case QosChoice::System: return "system";
    case QosChoice::High: return "high";
    case QosChoice::Eco: return "eco";
  }
  return "unknown";
}

const char* to_string(runtime::TimerResolutionPolicy p) {
  switch (p) {
    case runtime::TimerResolutionPolicy::SystemManaged: return "system_managed";
    case runtime::TimerResolutionPolicy::AlwaysHonor: return "always_honor";
    case runtime::TimerResolutionPolicy::AllowIgnore: return "allow_ignore";
  }
  return "unknown";
}

namespace {

// The only priority classes procctl can set on a target. REALTIME_PRIORITY_CLASS is unreachable by construction.
constexpr uint32_t priority_class_of(PriorityChoice c) {
  switch (c) {
    case PriorityChoice::Normal: return NORMAL_PRIORITY_CLASS;
    case PriorityChoice::AboveNormal: return ABOVE_NORMAL_PRIORITY_CLASS;
    case PriorityChoice::High: return HIGH_PRIORITY_CLASS;
  }
  return NORMAL_PRIORITY_CLASS;
}
static_assert(priority_class_of(PriorityChoice::Normal) != REALTIME_PRIORITY_CLASS &&
              priority_class_of(PriorityChoice::AboveNormal) != REALTIME_PRIORITY_CLASS &&
              priority_class_of(PriorityChoice::High) != REALTIME_PRIORITY_CLASS);

json::Value ids_json(const std::vector<uint32_t>& ids) {
  json::Value a = json::Value::array();
  for (uint32_t id : ids) a.push(id);
  return a;
}

// One validated knob of a request.
struct PlannedKnob {
  KnobOutcome out;
  bool valid = false;
};

Tier min_tier(Tier a, Tier b) { return static_cast<uint8_t>(a) < static_cast<uint8_t>(b) ? a : b; }
Tier max_tier(Tier a, Tier b) { return static_cast<uint8_t>(a) < static_cast<uint8_t>(b) ? b : a; }
bool tier_le(Tier a, Tier b) { return static_cast<uint8_t>(a) <= static_cast<uint8_t>(b); }

struct Validated {
  std::vector<PlannedKnob> knobs;
  std::vector<uint32_t> cpu_ids;
};

Validated validate(const KnobRequest& r) {
  Validated v;
  if (r.cpu_sets) {
    PlannedKnob k;
    k.out.knob = "cpu_sets";
    k.out.tier_required = Tier::T2_SetLimited;
    auto ids = resolve_cpu_sets(*r.cpu_sets, r.explicit_cpu_set_ids);
    json::Value req;
    req["choice"] = to_string(*r.cpu_sets);
    if (ids) {
      req["ids"] = ids_json(*ids);
      v.cpu_ids = *ids;
      k.valid = true;
    } else {
      k.out.error = ids.error();
    }
    k.out.requested = req;
    v.knobs.push_back(std::move(k));
  }
  if (r.priority) {
    PlannedKnob k;
    k.out.knob = "priority";
    k.out.tier_required = Tier::T3_SetInformation;
    k.out.requested = to_string(*r.priority);
    if (*r.priority == PriorityChoice::High && !r.explicit_high) {
      k.out.error = make_error(Errc::invalid_request, 0, "HIGH priority requires explicit_high");
    } else {
      k.valid = true;
    }
    v.knobs.push_back(std::move(k));
  }
  if (r.qos) {
    PlannedKnob k;
    k.out.knob = "qos";
    k.out.tier_required = Tier::T3_SetInformation;
    k.out.requested = to_string(*r.qos);
    k.valid = true;
    v.knobs.push_back(std::move(k));
  }
  if (r.timer_resolution) {
    PlannedKnob k;
    k.out.knob = "timer_resolution";
    k.out.tier_required = Tier::T3_SetInformation;
    k.out.requested = to_string(*r.timer_resolution);
    k.valid = true;
    v.knobs.push_back(std::move(k));
  }
  if (r.memory_priority) {
    PlannedKnob k;
    k.out.knob = "memory_priority";
    k.out.tier_required = Tier::T3_SetInformation;
    k.out.requested = *r.memory_priority;
    if (*r.memory_priority > MEMORY_PRIORITY_NORMAL) {
      k.out.error = make_error(Errc::invalid_request, 0, "memory priority must be MEMORY_PRIORITY_LOWEST..NORMAL (0..5)");
    } else {
      k.valid = true;
    }
    v.knobs.push_back(std::move(k));
  }
  return v;
}

void fail_pending(std::vector<PlannedKnob>& knobs, const Error& e) {
  for (auto& k : knobs)
    if (k.valid && !k.out.attempted && !k.out.error.failed()) k.out.error = e;
}

void finish(KnobResult& r, std::vector<PlannedKnob>& knobs) {
  for (auto& k : knobs) r.knobs.push_back(std::move(k.out));
}

// The fields set in `want` whose value in `now` differs (power throttling: control/state masks, as same_values()). A
// field `now` could not read counts as different.
ProcessState differing_fields(const ProcessState& now, const ProcessState& want) {
  ProcessState d;
  if (want.priority_class && now.priority_class != want.priority_class) d.priority_class = want.priority_class;
  if (want.default_cpu_sets && now.default_cpu_sets != want.default_cpu_sets) d.default_cpu_sets = want.default_cpu_sets;
  if (want.power_throttling &&
      (!now.power_throttling || now.power_throttling->control_mask != want.power_throttling->control_mask ||
       now.power_throttling->state_mask != want.power_throttling->state_mask))
    d.power_throttling = want.power_throttling;
  if (want.memory_priority && now.memory_priority != want.memory_priority) d.memory_priority = want.memory_priority;
  return d;
}

uint32_t apply_qos_bits(uint32_t control, uint32_t& state, QosChoice q) {
  const uint32_t bit = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
  switch (q) {
    case QosChoice::System: control &= ~bit; state &= ~bit; break;
    case QosChoice::High: control |= bit; state &= ~bit; break;
    case QosChoice::Eco: control |= bit; state |= bit; break;
  }
  return control;
}

uint32_t apply_timer_bits(uint32_t control, uint32_t& state, runtime::TimerResolutionPolicy p) {
  const uint32_t bit = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
  switch (p) {
    case runtime::TimerResolutionPolicy::SystemManaged: control &= ~bit; state &= ~bit; break;
    case runtime::TimerResolutionPolicy::AlwaysHonor: control |= bit; state &= ~bit; break;
    case runtime::TimerResolutionPolicy::AllowIgnore: control |= bit; state |= bit; break;
  }
  return control;
}

// Core of apply(): `h` is open with `tier` rights and already verified against `id`.
void apply_verified(HANDLE h, Tier tier, const KnobRequest& request, const ApplyPolicy& policy, KnobResult& r,
                    Validated& v) {
  r.tier_used = tier;
  r.before = read_state(h);
  const ProcessState& before = r.before;
  ProcessState target;
  ProcessState before_subset;

  auto eligible = [&](PlannedKnob& k) { return k.valid && !k.out.error.failed() && tier_le(k.out.tier_required, tier); };
  auto cannot_read = [](PlannedKnob& k, uint32_t err) {
    k.out.error = make_error(Errc::win32, err,
                             "current value unreadable (win32 " + std::to_string(err) +
                                 "): refusing to change what could not be restored");
  };

  std::optional<runtime::PowerThrottlingState> pt;
  for (auto& k : v.knobs) {
    if (!eligible(k)) continue;
    if (k.out.knob == "cpu_sets") {
      if (!before.default_cpu_sets) { cannot_read(k, before.default_cpu_sets_error); continue; }
      target.default_cpu_sets = v.cpu_ids;
      before_subset.default_cpu_sets = before.default_cpu_sets;
    } else if (k.out.knob == "priority") {
      if (!before.priority_class) { cannot_read(k, before.priority_class_error); continue; }
      target.priority_class = priority_class_of(*request.priority);
      before_subset.priority_class = before.priority_class;
    } else if (k.out.knob == "qos" || k.out.knob == "timer_resolution") {
      if (!before.power_throttling) { cannot_read(k, before.power_throttling_error); continue; }
      if (!pt) pt = before.power_throttling;
      if (k.out.knob == "qos") {
        pt->control_mask = apply_qos_bits(pt->control_mask, pt->state_mask, *request.qos);
      } else {
        pt->control_mask = apply_timer_bits(pt->control_mask, pt->state_mask, *request.timer_resolution);
      }
      before_subset.power_throttling = before.power_throttling;
    } else if (k.out.knob == "memory_priority") {
      if (!before.memory_priority) { cannot_read(k, before.memory_priority_error); continue; }
      target.memory_priority = *request.memory_priority;
      before_subset.memory_priority = before.memory_priority;
    }
  }
  if (pt) {
    pt->version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    target.power_throttling = pt;
  }
  if (state_empty(target)) return;

  // Journal FIRST: the record must be on disk before anything changes. The recorded cap bounds the tier a later
  // restore may open (an anti-cheat target is never reopened above T2, not even to undo).
  const Tier journal_cap = policy.anti_cheat ? min_tier(policy.max_tier, Tier::T2_SetLimited) : policy.max_tier;
  auto rec = policy.journal->record(kJournalKindProcessState, identity_key(r.identity),
                                    journal_before(r.identity, journal_cap, before_subset), to_json(target));
  if (!rec) {
    const Error e = make_error(Errc::journal, 0, "undo journal record failed (nothing changed): " + rec.error());
    r.error = e;
    for (auto& k : v.knobs)
      if (eligible(k)) k.out.error = e;
    return;
  }
  r.journal_id = *rec;

  const StateWrite w = write_state(h, target);
  const ProcessState after = read_state(h);
  if (!w.ok() && same_values(project(after, before_subset), before_subset)) {
    // Every journaled field still holds its "before" value: nothing changed, so close the record now instead of
    // leaving an entry whose restore would hit the same failure.
    if (auto m = policy.journal->mark_restored(*r.journal_id); m) {
      r.journal_id.reset();
    } else {
      VI_WARN("procctl: closing an unchanged journal record failed: %s", m.error().c_str());
    }
  }
  for (auto& k : v.knobs) {
    if (!eligible(k)) continue;
    k.out.attempted = true;
    k.out.tier_used = tier;
    uint32_t err = 0;
    bool match = false;
    if (k.out.knob == "cpu_sets") {
      err = w.default_cpu_sets_error;
      if (after.default_cpu_sets) {
        k.out.achieved = ids_json(*after.default_cpu_sets);
        match = *after.default_cpu_sets == v.cpu_ids;
      }
    } else if (k.out.knob == "priority") {
      err = w.priority_class_error;
      if (after.priority_class) {
        k.out.achieved = *after.priority_class;
        match = *after.priority_class == *target.priority_class;
      }
    } else if (k.out.knob == "qos") {
      err = w.power_throttling_error;
      if (after.power_throttling) {
        const std::string name = qos_name(*after.power_throttling);
        k.out.achieved = name;
        match = name == to_string(*request.qos);
      }
    } else if (k.out.knob == "timer_resolution") {
      err = w.power_throttling_error;
      if (after.power_throttling) {
        const std::string name = timer_name(*after.power_throttling);
        k.out.achieved = name;
        match = name == to_string(*request.timer_resolution);
      }
    } else if (k.out.knob == "memory_priority") {
      err = w.memory_priority_error;
      if (after.memory_priority) {
        k.out.achieved = *after.memory_priority;
        match = *after.memory_priority == *target.memory_priority;
      }
    }
    if (err) {
      k.out.error = from_win32(err, "set " + k.out.knob);
      if (err == ERROR_ACCESS_DENIED)
        VI_WARN("procctl: %s on pid %u: ACCESS_DENIED (logged, not retried)", k.out.knob.c_str(), r.identity.pid);
    } else if (!match) {
      k.out.error = make_error(Errc::win32, 0, "read-back differs from the request");
    } else {
      k.out.ok = true;
    }
  }
}

}  // namespace

std::expected<std::vector<uint32_t>, Error> resolve_cpu_sets(CpuSetChoice choice,
                                                             const std::vector<uint32_t>& explicit_ids) {
  const runtime::Topology* topo = nullptr;
  try {
    topo = &runtime::system_topology();
  } catch (const std::exception& e) {
    return std::unexpected(make_error(Errc::win32, 0, std::string("topology unavailable: ") + e.what()));
  }
  std::vector<uint32_t> ids;
  switch (choice) {
    case CpuSetChoice::Unset: return ids;
    case CpuSetChoice::POnly: ids = topo->performance_class().cpu_set_ids; break;
    case CpuSetChoice::EOnly: ids = topo->efficiency_class().cpu_set_ids; break;
    case CpuSetChoice::All:
      for (const auto& cs : topo->cpu_sets) ids.push_back(cs.id);
      break;
    case CpuSetChoice::ExplicitIds:
      if (explicit_ids.empty())
        return std::unexpected(make_error(Errc::invalid_request, 0, "explicit_ids needs at least one CPU set ID"));
      for (uint32_t id : explicit_ids) {
        if (!topo->find_cpu_set(id))
          return std::unexpected(make_error(Errc::invalid_request, 0, "unknown CPU set ID " + std::to_string(id)));
        ids.push_back(id);
      }
      break;
  }
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  if (ids.empty()) return std::unexpected(make_error(Errc::invalid_request, 0, "the CPU set choice resolved to no IDs"));
  return ids;
}

bool KnobResult::all_ok() const {
  if (error.failed()) return false;
  return std::all_of(knobs.begin(), knobs.end(), [](const KnobOutcome& k) { return k.ok; });
}

const KnobOutcome* KnobResult::find(std::string_view knob) const {
  for (const auto& k : knobs)
    if (k.knob == knob) return &k;
  return nullptr;
}

json::Value to_json(const KnobResult& r) {
  json::Value v;
  v["identity"] = to_json(r.identity);
  v["tier_used"] = to_string(r.tier_used);
  if (r.journal_id) v["journal_id"] = *r.journal_id;
  if (r.error.failed()) v["error"] = to_string(r.error);
  v["before"] = to_json(r.before);
  json::Value knobs = json::Value::array();
  for (const auto& k : r.knobs) {
    json::Value o;
    o["knob"] = k.knob;
    o["requested"] = k.requested;
    o["achieved"] = k.achieved;
    o["tier_required"] = to_string(k.tier_required);
    o["tier_used"] = to_string(k.tier_used);
    o["attempted"] = k.attempted;
    o["ok"] = k.ok;
    if (k.error.failed()) {
      o["error"] = to_string(k.error);
      o["win32_error"] = k.error.win32;
    }
    knobs.push(o);
  }
  v["knobs"] = knobs;
  return v;
}

KnobResult apply_on_handle(NativeHandle process, Tier handle_tier, const ProcessIdentity& id,
                           const KnobRequest& request, const ApplyPolicy& policy) {
  KnobResult r;
  r.identity = id;
  Validated v = validate(request);
  if (v.knobs.empty()) return r;
  if (!policy.journal) {
    r.error = make_error(Errc::journal, 0, "an UndoJournal is required: every change is journaled before it is applied");
    fail_pending(v.knobs, r.error);
    finish(r, v.knobs);
    return r;
  }
  if (Error e = verify_identity(static_cast<HANDLE>(process), id); e.failed()) {
    r.error = e;
    fail_pending(v.knobs, e);
    finish(r, v.knobs);
    return r;
  }
  const Tier cap = policy.anti_cheat ? min_tier(policy.max_tier, Tier::T2_SetLimited) : policy.max_tier;
  const Tier usable = min_tier(cap, handle_tier);
  for (auto& k : v.knobs)
    if (k.valid && !tier_le(k.out.tier_required, usable))
      k.out.error = make_error(Errc::tier_cap, 0,
                               std::string("needs ") + to_string(k.out.tier_required) + ", allowed " + to_string(usable) +
                                   (policy.anti_cheat ? " (anti-cheat cap)" : ""));
  apply_verified(static_cast<HANDLE>(process), usable, request, policy, r, v);
  finish(r, v.knobs);
  return r;
}

KnobResult apply(const ProcessIdentity& id, const KnobRequest& request, const ApplyPolicy& policy) {
  KnobResult r;
  r.identity = id;
  Validated v = validate(request);
  if (v.knobs.empty()) return r;
  if (!policy.journal) {
    r.error = make_error(Errc::journal, 0, "an UndoJournal is required: every change is journaled before it is applied");
    fail_pending(v.knobs, r.error);
    finish(r, v.knobs);
    return r;
  }
  const Tier cap = policy.anti_cheat ? min_tier(policy.max_tier, Tier::T2_SetLimited) : policy.max_tier;
  Tier required = Tier::T0_NoHandle;
  for (auto& k : v.knobs) {
    if (!k.valid) continue;
    if (!tier_le(k.out.tier_required, cap)) {
      k.out.error = make_error(Errc::tier_cap, 0,
                               std::string("needs ") + to_string(k.out.tier_required) + ", allowed " + to_string(cap) +
                                   (policy.anti_cheat ? " (anti-cheat cap)" : ""));
      continue;
    }
    required = max_tier(required, k.out.tier_required);
  }
  if (required == Tier::T0_NoHandle) {  // nothing eligible
    finish(r, v.knobs);
    return r;
  }

  // Exactly ONE OpenProcess attempt, with the lowest tier that covers every eligible knob. ACCESS_DENIED is logged and
  // never retried, not even with fewer rights: a caller that wants the T2 knobs alone asks again with max_tier = T2.
  auto h = open_process(id, required);
  if (!h) {
    if (h.error().code == Errc::access_denied)
      VI_WARN("procctl: OpenProcess(%s) on pid %u: ACCESS_DENIED (logged, not retried)%s", to_string(required), id.pid,
              policy.anti_cheat ? " [anti-cheat target]" : "");
    r.error = h.error();
    fail_pending(v.knobs, h.error());
    finish(r, v.knobs);
    return r;
  }
  apply_verified(h->get(), required, request, policy, r, v);
  finish(r, v.knobs);
  return r;  // the handle closes here: nothing is held after apply()
}

// ---- restore ----------------------------------------------------------------------------------------------------

std::expected<RestoreOutcome, Error> restore_process_state(const JournalEntry& entry) {
  if (entry.kind != kJournalKindProcessState)
    return std::unexpected(make_error(Errc::invalid_request, 0, "not a process_state entry: " + entry.kind));
  const auto* pid = entry.before.find("pid");
  const auto* ct = entry.before.find("create_time");
  const auto* state = entry.before.find("state");
  if (!pid || !ct || !state || !pid->as_uint64() || !ct->as_uint64())
    return std::unexpected(make_error(Errc::invalid_request, 0, "malformed process_state record"));
  auto before = state_from_json(*state);
  if (!before) return std::unexpected(make_error(Errc::invalid_request, 0, "malformed process_state record state"));
  Tier cap = Tier::T3_SetInformation;
  if (const auto* mt = entry.before.find("max_tier"); mt && mt->as_uint64() && *mt->as_uint64() <= 3)
    cap = static_cast<Tier>(*mt->as_uint64());
  const Tier need = required_tier(*before);
  if (need == Tier::T0_NoHandle) return RestoreOutcome::Restored;  // nothing was changed
  if (!tier_le(need, cap))
    return std::unexpected(make_error(Errc::tier_cap, 0, "restoring needs a tier above the recorded cap"));

  ProcessIdentity id;
  id.pid = static_cast<uint32_t>(*pid->as_uint64());
  id.create_time = *ct->as_uint64();
  if (id.pid == 0 || id.create_time == 0)
    return std::unexpected(make_error(Errc::invalid_request, 0, "process_state record without pid / create_time"));

  // Identity FIRST, through a T1 handle (PROCESS_QUERY_LIMITED_INFORMATION is granted on almost every process, protected
  // ones included). After a reboot every journaled PID may name an unrelated process — often a SYSTEM service that would
  // deny the write tier — and that must be skipped, not reported as a failed restore. The write handle is opened only
  // for the very process that was changed: the T1 handle held meanwhile keeps that process object, and so its PID,
  // from being reused in between.
  auto t1 = open_pid(id.pid, Tier::T1_QueryLimited);
  if (!t1) {
    if (t1.error().code == Errc::not_found) return RestoreOutcome::SkippedExited;
    if (t1.error().code == Errc::access_denied) {  // cannot even query: decide from Toolhelp alone (no handle)
      if (auto snap = snapshot_processes(SnapshotOptions{.query_details = false})) {
        const bool listed = std::any_of(snap->begin(), snap->end(),
                                        [&](const ProcessInfo& p) { return p.identity.pid == id.pid; });
        if (!listed) return RestoreOutcome::SkippedExited;
      }
    }
    return std::unexpected(t1.error());
  }
  auto now = create_time_of(t1->get());
  if (!now) return std::unexpected(now.error());
  if (*now != id.create_time) return RestoreOutcome::SkippedPidReused;
  if (process_exited(t1->get())) return RestoreOutcome::SkippedExited;

  // Only the journaled fields that no longer hold their "before" value are written (read through the T1 handle). A
  // field that is already back is left alone, so a setter that failed during the original change (which is why the
  // record stayed open with a partly applied state) cannot make this record fail forever, and a record whose state is
  // already restored never opens the write tier at all. A field the T1 read could not get counts as changed.
  ProcessState target = differing_fields(read_state(t1->get()), *before);
  if (state_empty(target)) return RestoreOutcome::Restored;
  if (target.power_throttling && target.power_throttling->version == 0)
    target.power_throttling->version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  auto h = open_pid(id.pid, required_tier(target));  // same process: pinned by `t1`
  if (!h) return std::unexpected(h.error());

  const StateWrite w = write_state(h->get(), target);
  if (!w.ok()) {
    const uint32_t err = w.priority_class_error   ? w.priority_class_error
                         : w.default_cpu_sets_error ? w.default_cpu_sets_error
                         : w.power_throttling_error ? w.power_throttling_error
                                                    : w.memory_priority_error;
    return std::unexpected(from_win32(err, "restore process state of pid " + std::to_string(id.pid)));
  }
  if (!same_values(project(read_state(h->get()), *before), *before))
    return std::unexpected(make_error(Errc::win32, 0, "restore read-back differs for pid " + std::to_string(id.pid)));
  return RestoreOutcome::Restored;
}

void register_process_state_restorer(UndoJournal& journal) {
  journal.register_restorer(std::string(kJournalKindProcessState),
                            [](const JournalEntry& e) -> std::expected<void, std::string> {
                              auto r = restore_process_state(e);
                              if (!r) return std::unexpected(to_string(r.error()));
                              return {};
                            });
}

std::expected<void, Error> restore(const KnobResult& result, UndoJournal& journal) {
  if (!result.journal_id) return {};
  for (const auto& e : journal.pending()) {
    if (e.id != *result.journal_id) continue;
    auto r = restore_process_state(e);
    if (!r) return std::unexpected(r.error());
    if (auto m = journal.mark_restored(e.id); !m)
      return std::unexpected(make_error(Errc::journal, 0, "restored, but marking the journal failed: " + m.error()));
    return {};
  }
  return {};  // not pending: already restored
}

}  // namespace vi::procctl
