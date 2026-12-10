#pragma once
// PowerModeGuard — OPT-IN (vi_tune default OFF) change of the user-configured Windows power mode for a sweep.
//
//   * describe(): dry-run text; reads only.
//   * apply(): saves the current AC/DC modes (PowerGetUserConfiguredACPowerMode / DC, powrprof.h:445-453), writes an
//     UndoJournal record of kind "power_mode" BEFORE setting, then sets (PowerSetUserConfiguredACPowerMode / DC,
//     powrprof.h:455-463) one of GUID_POWER_MODE_BEST_EFFICIENCY / NONE / BEST_PERFORMANCE (winnt.h:17838-17862),
//     and reads the result back.
//   * The destructor and restore() put the saved modes back; after a crash the journal restorer does
//     (register_power_mode_restorer).
//   * While applied, EFFECTIVE_POWER_MODE_V2 notifications (powersetting.h:140-183) are recorded, so a run can see
//     that battery saver / Game Mode / the OEM stack overrode the user mode (MS Learn: the user mode "can be overridden
//     by other system signals").
//   * PowerSetActiveOverlayScheme (undocumented) is never called.
// This is a persistent, system-wide user setting: it must only be changed after the owner opted in for a sweep and
// saw the dry-run text. Whether the set call needs elevation on build 26340 is UNVERIFIED.
#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "vi/procctl/procctl.h"

namespace vi::procctl {

namespace detail {
struct PowerModeWatch;  // effective-mode notification state (power_mode.cpp)
}

struct PowerModeGuid {
  uint32_t data1 = 0;
  uint16_t data2 = 0;
  uint16_t data3 = 0;
  std::array<uint8_t, 8> data4{};
  friend bool operator==(const PowerModeGuid&, const PowerModeGuid&) = default;
};
std::string to_string(const PowerModeGuid& g);  // "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" (lower case)
std::optional<PowerModeGuid> parse_power_mode_guid(std::string_view s);

// The three documented user power modes (MS Learn PowerSetUserConfiguredACPowerMode).
enum class PowerMode : uint8_t { BestEfficiency, Balanced, BestPerformance };
PowerModeGuid to_guid(PowerMode m);  // Balanced = GUID_POWER_MODE_NONE
std::optional<PowerMode> from_guid(const PowerModeGuid& g);
const char* to_string(PowerMode m);
std::string describe_guid(const PowerModeGuid& g);  // "best_performance (ded574b5-...)" / "unknown (...)"

// The four powrprof calls, injectable for tests. Every method returns a Win32 error code (0 = ERROR_SUCCESS), exactly
// like the powrprof functions.
class PowerApi {
 public:
  virtual ~PowerApi() = default;
  virtual uint32_t get_ac(PowerModeGuid& out) = 0;
  virtual uint32_t get_dc(PowerModeGuid& out) = 0;
  virtual uint32_t set_ac(const PowerModeGuid& mode) = 0;
  virtual uint32_t set_dc(const PowerModeGuid& mode) = 0;
};
std::shared_ptr<PowerApi> system_power_api();  // the real powrprof functions

struct PowerModeSnapshot {
  std::optional<PowerModeGuid> ac;
  std::optional<PowerModeGuid> dc;
  uint32_t ac_error = 0;
  uint32_t dc_error = 0;
};
PowerModeSnapshot read_power_modes(PowerApi& api);  // reads only

struct PowerModeRequest {
  std::optional<PowerMode> ac;
  std::optional<PowerMode> dc;
  bool empty() const { return !ac && !dc; }
};

struct EffectiveModeChange {
  int mode = -1;         // EFFECTIVE_POWER_MODE value
  std::string name;      // "balanced", "game_mode", ...
  uint64_t unix_ms = 0;  // when the notification arrived
};
const char* effective_power_mode_name(int mode);

inline constexpr std::string_view kJournalKindPowerMode = "power_mode";
inline constexpr std::string_view kJournalKeyPowerMode = "user_configured_power_mode";

class PowerModeGuard {
 public:
  struct Options {
    bool watch_effective_mode = true;  // PowerRegisterForEffectivePowerModeNotifications while applied
  };
  explicit PowerModeGuard(UndoJournal& journal, std::shared_ptr<PowerApi> api = system_power_api());
  PowerModeGuard(UndoJournal& journal, std::shared_ptr<PowerApi> api, Options options);
  ~PowerModeGuard();  // restore() when apply() changed anything (errors are logged)
  PowerModeGuard(const PowerModeGuard&) = delete;
  PowerModeGuard& operator=(const PowerModeGuard&) = delete;

  // Dry run: one line per requested side, "power mode (AC): balanced (...) -> best_performance (...)". Reads only.
  std::string describe(const PowerModeRequest& request) const;

  // Save -> journal -> set -> read back. Refuses (nothing changed) when a requested side cannot be read (it could not
  // be restored), when the journal record fails, or when already applied.
  std::expected<void, Error> apply(const PowerModeRequest& request);
  // Puts the saved modes back and marks the journal record restored. No-op when nothing is applied.
  std::expected<void, Error> restore();

  bool active() const { return journal_id_.has_value(); }
  const PowerModeSnapshot& saved() const { return saved_; }
  const PowerModeSnapshot& achieved() const { return achieved_; }
  std::vector<EffectiveModeChange> effective_mode_changes() const;

 private:
  void start_watch();
  void stop_watch();

  UndoJournal& journal_;
  std::shared_ptr<PowerApi> api_;
  Options options_;
  PowerModeRequest applied_;
  PowerModeSnapshot saved_;
  PowerModeSnapshot achieved_;
  std::optional<uint64_t> journal_id_;
  std::unique_ptr<detail::PowerModeWatch> watch_;
  std::vector<EffectiveModeChange> finished_changes_;
};

// Restorer for kind "power_mode": sets the journaled "before" modes through `api`.
void register_power_mode_restorer(UndoJournal& journal, std::shared_ptr<PowerApi> api = system_power_api());

}  // namespace vi::procctl
