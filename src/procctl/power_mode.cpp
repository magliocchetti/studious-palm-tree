// vi::procctl PowerModeGuard: journaled, restorable change of the user-configured power mode (opt-in).
#include "vi/procctl/power_mode.h"

#include <powrprof.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <unordered_map>

#include "internal.h"
#include "vi/core/log.h"
#include "vi/core/undo_journal.h"

namespace vi::procctl {

using namespace detail;

namespace {

GUID to_win(const PowerModeGuid& g) {
  GUID w{};
  w.Data1 = g.data1;
  w.Data2 = g.data2;
  w.Data3 = g.data3;
  for (size_t i = 0; i < 8; ++i) w.Data4[i] = g.data4[i];
  return w;
}

PowerModeGuid from_win(const GUID& w) {
  PowerModeGuid g;
  g.data1 = w.Data1;
  g.data2 = w.Data2;
  g.data3 = w.Data3;
  for (size_t i = 0; i < 8; ++i) g.data4[i] = w.Data4[i];
  return g;
}

uint64_t unix_ms_now() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

class SystemPowerApi final : public PowerApi {
 public:
  uint32_t get_ac(PowerModeGuid& out) override {
    GUID g{};
    const DWORD rc = PowerGetUserConfiguredACPowerMode(&g);
    if (rc == ERROR_SUCCESS) out = from_win(g);
    return rc;
  }
  uint32_t get_dc(PowerModeGuid& out) override {
    GUID g{};
    const DWORD rc = PowerGetUserConfiguredDCPowerMode(&g);
    if (rc == ERROR_SUCCESS) out = from_win(g);
    return rc;
  }
  uint32_t set_ac(const PowerModeGuid& mode) override {
    const GUID g = to_win(mode);
    return PowerSetUserConfiguredACPowerMode(&g);
  }
  uint32_t set_dc(const PowerModeGuid& mode) override {
    const GUID g = to_win(mode);
    return PowerSetUserConfiguredDCPowerMode(&g);
  }
};

}  // namespace

// ---- GUIDs ------------------------------------------------------------------------------------------------------

std::string to_string(const PowerModeGuid& g) {
  char b[40];
  std::snprintf(b, sizeof b, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", static_cast<unsigned long>(g.data1),
                g.data2, g.data3, g.data4[0], g.data4[1], g.data4[2], g.data4[3], g.data4[4], g.data4[5], g.data4[6],
                g.data4[7]);
  return b;
}

std::optional<PowerModeGuid> parse_power_mode_guid(std::string_view s) {
  // xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx
  if (s.size() != 36 || s[8] != '-' || s[13] != '-' || s[18] != '-' || s[23] != '-') return std::nullopt;
  auto hex = [&](size_t pos, size_t n) -> std::optional<uint64_t> {
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i) {
      const char c = s[pos + i];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= static_cast<uint64_t>(c - '0');
      else if (c >= 'a' && c <= 'f') v |= static_cast<uint64_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= static_cast<uint64_t>(c - 'A' + 10);
      else return std::nullopt;
    }
    return v;
  };
  PowerModeGuid g;
  auto d1 = hex(0, 8), d2 = hex(9, 4), d3 = hex(14, 4);
  if (!d1 || !d2 || !d3) return std::nullopt;
  g.data1 = static_cast<uint32_t>(*d1);
  g.data2 = static_cast<uint16_t>(*d2);
  g.data3 = static_cast<uint16_t>(*d3);
  const size_t pos4[8] = {19, 21, 24, 26, 28, 30, 32, 34};
  for (size_t i = 0; i < 8; ++i) {
    auto b = hex(pos4[i], 2);
    if (!b) return std::nullopt;
    g.data4[i] = static_cast<uint8_t>(*b);
  }
  return g;
}

PowerModeGuid to_guid(PowerMode m) {
  switch (m) {
    case PowerMode::BestEfficiency: return from_win(GUID_POWER_MODE_BEST_EFFICIENCY);
    case PowerMode::Balanced: return from_win(GUID_POWER_MODE_NONE);
    case PowerMode::BestPerformance: return from_win(GUID_POWER_MODE_BEST_PERFORMANCE);
  }
  return from_win(GUID_POWER_MODE_NONE);
}

std::optional<PowerMode> from_guid(const PowerModeGuid& g) {
  for (PowerMode m : {PowerMode::BestEfficiency, PowerMode::Balanced, PowerMode::BestPerformance})
    if (to_guid(m) == g) return m;
  return std::nullopt;
}

const char* to_string(PowerMode m) {
  switch (m) {
    case PowerMode::BestEfficiency: return "best_efficiency";
    case PowerMode::Balanced: return "balanced";
    case PowerMode::BestPerformance: return "best_performance";
  }
  return "unknown";
}

std::string describe_guid(const PowerModeGuid& g) {
  const auto m = from_guid(g);
  return std::string(m ? to_string(*m) : "unknown") + " (" + to_string(g) + ")";
}

const char* effective_power_mode_name(int mode) {
  switch (mode) {
    case EffectivePowerModeBatterySaver: return "battery_saver";
    case EffectivePowerModeBetterBattery: return "better_battery";
    case EffectivePowerModeBalanced: return "balanced";
    case EffectivePowerModeHighPerformance: return "high_performance";
    case EffectivePowerModeMaxPerformance: return "max_performance";
    case EffectivePowerModeGameMode: return "game_mode";
    case EffectivePowerModeMixedReality: return "mixed_reality";
    default: return "unknown";
  }
}

std::shared_ptr<PowerApi> system_power_api() { return std::make_shared<SystemPowerApi>(); }

PowerModeSnapshot read_power_modes(PowerApi& api) {
  PowerModeSnapshot s;
  PowerModeGuid g;
  s.ac_error = api.get_ac(g);
  if (s.ac_error == 0) s.ac = g;
  s.dc_error = api.get_dc(g);
  if (s.dc_error == 0) s.dc = g;
  return s;
}

// ---- effective-mode watch -----------------------------------------------------------------------------------------

namespace detail {
struct PowerModeWatch {
  void* registration = nullptr;
  uint64_t id = 0;  // key of this watch in the process-wide registry below
};
}  // namespace detail

namespace {

// The notification callback runs on a system thread, and the documentation of
// PowerUnregisterFromEffectivePowerModeNotifications does not promise that it waits for a callback already running
// (vi_runtime probe.cpp makes the same choice). So the callback never receives a pointer into a guard: its context is a
// numeric watch id, looked up in a registry that lives for the whole process (allocated once, never freed). A callback
// that arrives after stop_watch() finds no entry and drops the sample.
struct WatchRegistry {
  std::mutex mu;
  uint64_t next_id = 1;
  std::unordered_map<uint64_t, std::vector<EffectiveModeChange>> live;
};
WatchRegistry& watch_registry() {
  static WatchRegistry* registry = new WatchRegistry();  // intentionally never destroyed (see above)
  return *registry;
}

// The first call reports the current mode (MS Learn: PowerRegisterForEffectivePowerModeNotifications).
VOID WINAPI record_effective_mode(EFFECTIVE_POWER_MODE mode, VOID* context) {
  const uint64_t id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(context));
  EffectiveModeChange c;
  c.mode = static_cast<int>(mode);
  c.name = effective_power_mode_name(c.mode);
  c.unix_ms = unix_ms_now();
  WatchRegistry& reg = watch_registry();
  std::lock_guard lock(reg.mu);
  if (auto it = reg.live.find(id); it != reg.live.end()) it->second.push_back(std::move(c));
}

}  // namespace

void PowerModeGuard::start_watch() {
  if (watch_) return;
  auto w = std::make_unique<detail::PowerModeWatch>();
  WatchRegistry& reg = watch_registry();
  {
    std::lock_guard lock(reg.mu);
    w->id = reg.next_id++;
    reg.live.emplace(w->id, std::vector<EffectiveModeChange>{});
  }
  const HRESULT hr = PowerRegisterForEffectivePowerModeNotifications(
      EFFECTIVE_POWER_MODE_V2, &record_effective_mode, reinterpret_cast<void*>(static_cast<uintptr_t>(w->id)),
      &w->registration);
  if (FAILED(hr) || !w->registration) {
    VI_WARN("PowerModeGuard: effective power mode notifications unavailable (%s)", vi::log::hresult_string(hr).c_str());
    std::lock_guard lock(reg.mu);
    reg.live.erase(w->id);
    return;
  }
  watch_ = std::move(w);
}

void PowerModeGuard::stop_watch() {
  if (!watch_) return;
  PowerUnregisterFromEffectivePowerModeNotifications(watch_->registration);
  WatchRegistry& reg = watch_registry();
  {
    std::lock_guard lock(reg.mu);
    if (auto it = reg.live.find(watch_->id); it != reg.live.end()) {
      finished_changes_.insert(finished_changes_.end(), it->second.begin(), it->second.end());
      reg.live.erase(it);
    }
  }
  watch_.reset();
}

std::vector<EffectiveModeChange> PowerModeGuard::effective_mode_changes() const {
  std::vector<EffectiveModeChange> out = finished_changes_;
  if (watch_) {
    WatchRegistry& reg = watch_registry();
    std::lock_guard lock(reg.mu);
    if (auto it = reg.live.find(watch_->id); it != reg.live.end())
      out.insert(out.end(), it->second.begin(), it->second.end());
  }
  return out;
}

// ---- guard ------------------------------------------------------------------------------------------------------

PowerModeGuard::PowerModeGuard(UndoJournal& journal, std::shared_ptr<PowerApi> api)
    : PowerModeGuard(journal, std::move(api), Options{}) {}

PowerModeGuard::PowerModeGuard(UndoJournal& journal, std::shared_ptr<PowerApi> api, Options options)
    : journal_(journal), api_(std::move(api)), options_(options) {
  if (!api_) api_ = system_power_api();
}

PowerModeGuard::~PowerModeGuard() {
  if (active()) {
    if (auto r = restore(); !r) VI_ERROR("PowerModeGuard: restore in destructor failed: %s", r.error().message.c_str());
  }
  stop_watch();
}

std::string PowerModeGuard::describe(const PowerModeRequest& request) const {
  if (request.empty()) return "power mode: no change\n";
  const PowerModeSnapshot now = read_power_modes(*api_);
  std::string out;
  auto line = [&](const char* side, const std::optional<PowerModeGuid>& cur, uint32_t err, PowerMode want) {
    out += std::string("power mode (") + side + "): ";
    if (cur) {
      out += describe_guid(*cur) + " -> " + describe_guid(to_guid(want));
      if (*cur == to_guid(want)) out += " (already set)";
    } else {
      out += "unreadable (win32 " + std::to_string(err) + ") -> refused";
    }
    out += '\n';
  };
  if (request.ac) line("AC", now.ac, now.ac_error, *request.ac);
  if (request.dc) line("DC", now.dc, now.dc_error, *request.dc);
  return out;
}

std::expected<void, Error> PowerModeGuard::apply(const PowerModeRequest& request) {
  if (active()) return std::unexpected(make_error(Errc::invalid_request, 0, "power mode already applied by this guard"));
  if (request.empty()) return {};
  const PowerModeSnapshot now = read_power_modes(*api_);
  if (request.ac && !now.ac)
    return std::unexpected(make_error(Errc::win32, now.ac_error, "AC power mode unreadable: it could not be restored"));
  if (request.dc && !now.dc)
    return std::unexpected(make_error(Errc::win32, now.dc_error, "DC power mode unreadable: it could not be restored"));

  json::Value before = json::Value::object();
  json::Value after = json::Value::object();
  if (request.ac) {
    before["ac"] = to_string(*now.ac);
    after["ac"] = to_string(to_guid(*request.ac));
  }
  if (request.dc) {
    before["dc"] = to_string(*now.dc);
    after["dc"] = to_string(to_guid(*request.dc));
  }
  // Journal BEFORE setting: a crash after the set is undone by the journal restorer.
  auto id = journal_.record(kJournalKindPowerMode, kJournalKeyPowerMode, before, after);
  if (!id) return std::unexpected(make_error(Errc::journal, 0, "undo journal record failed (nothing changed): " + id.error()));
  journal_id_ = *id;
  applied_ = request;
  saved_ = PowerModeSnapshot{};
  if (request.ac) saved_.ac = now.ac;
  if (request.dc) saved_.dc = now.dc;
  if (options_.watch_effective_mode) start_watch();

  Error first;
  if (request.ac) {
    if (const uint32_t rc = api_->set_ac(to_guid(*request.ac)); rc != 0 && !first.failed())
      first = from_win32(rc, "PowerSetUserConfiguredACPowerMode");
  }
  if (request.dc) {
    if (const uint32_t rc = api_->set_dc(to_guid(*request.dc)); rc != 0 && !first.failed())
      first = from_win32(rc, "PowerSetUserConfiguredDCPowerMode");
  }
  achieved_ = read_power_modes(*api_);
  if (first.failed()) {
    // Nothing changed (every requested side still reads its saved value): close the record now, so the journal is
    // not left with an entry whose restore would hit the same failure forever (e.g. a set that needs elevation).
    const bool unchanged = (!request.ac || (achieved_.ac && achieved_.ac == saved_.ac)) &&
                           (!request.dc || (achieved_.dc && achieved_.dc == saved_.dc));
    if (unchanged) {
      stop_watch();
      const uint64_t closed = *journal_id_;
      journal_id_.reset();
      applied_ = PowerModeRequest{};
      if (auto m = journal_.mark_restored(closed); !m) VI_WARN("PowerModeGuard: closing an unchanged record failed: %s", m.error().c_str());
    }
    return std::unexpected(first);  // otherwise still active: restore() / the destructor put back what changed
  }
  if ((request.ac && achieved_.ac != to_guid(*request.ac)) || (request.dc && achieved_.dc != to_guid(*request.dc)))
    return std::unexpected(make_error(Errc::win32, 0, "power mode read-back differs from the request"));
  return {};
}

std::expected<void, Error> PowerModeGuard::restore() {
  if (!active()) return {};
  Error first;
  if (applied_.ac && saved_.ac) {
    if (const uint32_t rc = api_->set_ac(*saved_.ac); rc != 0) first = from_win32(rc, "restore AC power mode");
  }
  if (applied_.dc && saved_.dc) {
    if (const uint32_t rc = api_->set_dc(*saved_.dc); rc != 0 && !first.failed())
      first = from_win32(rc, "restore DC power mode");
  }
  if (first.failed()) return std::unexpected(first);  // stays pending in the journal
  stop_watch();
  const uint64_t id = *journal_id_;
  journal_id_.reset();
  applied_ = PowerModeRequest{};
  if (auto m = journal_.mark_restored(id); !m)
    return std::unexpected(make_error(Errc::journal, 0, "power mode restored, but marking the journal failed: " + m.error()));
  return {};
}

void register_power_mode_restorer(UndoJournal& journal, std::shared_ptr<PowerApi> api) {
  if (!api) api = system_power_api();
  journal.register_restorer(std::string(kJournalKindPowerMode),
                            [api](const JournalEntry& e) -> std::expected<void, std::string> {
                              for (const char* side : {"ac", "dc"}) {
                                const auto* v = e.before.find(side);
                                if (!v) continue;
                                const auto* s = v->as_string();
                                auto g = s ? parse_power_mode_guid(*s) : std::nullopt;
                                if (!g) return std::unexpected(std::string("malformed power_mode record (") + side + ")");
                                const uint32_t rc = side[0] == 'a' ? api->set_ac(*g) : api->set_dc(*g);
                                if (rc != 0)
                                  return std::unexpected(std::string("restore ") + side + " power mode: " +
                                                         win32_error_string(rc));
                              }
                              return {};
                            });
}

}  // namespace vi::procctl
