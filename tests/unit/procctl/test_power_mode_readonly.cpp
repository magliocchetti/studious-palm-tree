// test_procctl_power_mode_readonly: the user-configured power mode is only READ. The get calls succeed or report a
// Win32 error; describe() (the dry run) never sets anything. The set/restore path runs only when the owner exports
// VI_TEST_ALLOW_POWER_MODE=1 (nobody does in wave 1), otherwise that case is skipped.
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "procctl_test_support.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/power_mode.h"

using namespace vi::procctl;
using namespace vi::procctl::testing;

namespace {

// Wraps the real API but REFUSES every set: a bug in the guard can never change the machine from these tests.
class ReadOnlyPowerApi final : public PowerApi {
 public:
  explicit ReadOnlyPowerApi(std::shared_ptr<PowerApi> real) : real_(std::move(real)) {}
  int set_attempts = 0;
  uint32_t get_ac(PowerModeGuid& out) override { return real_->get_ac(out); }
  uint32_t get_dc(PowerModeGuid& out) override { return real_->get_dc(out); }
  uint32_t set_ac(const PowerModeGuid&) override {
    ++set_attempts;
    return ERROR_ACCESS_DENIED;
  }
  uint32_t set_dc(const PowerModeGuid&) override {
    ++set_attempts;
    return ERROR_ACCESS_DENIED;
  }

 private:
  std::shared_ptr<PowerApi> real_;
};

bool power_mode_writes_allowed() {
  char* v = nullptr;
  size_t n = 0;
  if (_dupenv_s(&v, &n, "VI_TEST_ALLOW_POWER_MODE") != 0 || !v) return false;
  const bool yes = std::string(v) == "1";
  std::free(v);
  return yes;
}

}  // namespace

VI_TEST(power_mode_get_succeeds_or_reports_win32_error) {
  auto api = system_power_api();
  for (int side = 0; side < 2; ++side) {
    PowerModeGuid g;
    const uint32_t rc = side == 0 ? api->get_ac(g) : api->get_dc(g);
    if (rc == 0) {
      std::printf("user power mode (%s): %s\n", side == 0 ? "AC" : "DC", describe_guid(g).c_str());
      VI_CHECK(parse_power_mode_guid(to_string(g)) == g);  // GUID text round trip
    } else {
      std::printf("user power mode (%s): %s\n", side == 0 ? "AC" : "DC", vi::win32_error_string(rc).c_str());
      VI_CHECK(!vi::win32_error_string(rc).empty());
    }
  }
  // read_power_modes() agrees with the direct calls.
  const PowerModeSnapshot s = read_power_modes(*api);
  PowerModeGuid ac;
  const uint32_t rc = api->get_ac(ac);
  VI_CHECK_EQ(s.ac_error, rc);
  if (rc == 0) VI_CHECK(s.ac == ac);
}

VI_TEST(power_mode_guids_match_the_sdk) {
  VI_CHECK_EQ(to_string(to_guid(PowerMode::BestEfficiency)), std::string("961cc777-2547-4f9d-8174-7d86181b8a7a"));
  VI_CHECK_EQ(to_string(to_guid(PowerMode::Balanced)), std::string("00000000-0000-0000-0000-000000000000"));
  VI_CHECK_EQ(to_string(to_guid(PowerMode::BestPerformance)), std::string("ded574b5-45a0-4f42-8737-46345c09c238"));
  for (PowerMode m : {PowerMode::BestEfficiency, PowerMode::Balanced, PowerMode::BestPerformance})
    VI_CHECK(from_guid(to_guid(m)) == m);
  VI_CHECK(!parse_power_mode_guid("not-a-guid").has_value());
  VI_CHECK(!parse_power_mode_guid("ded574b5-45a0-4f42-8737-46345c09c23g").has_value());
}

VI_TEST(power_mode_describe_is_read_only) {
  auto guarded = std::make_shared<ReadOnlyPowerApi>(system_power_api());
  vi::UndoJournal journal(fresh_dir(L"describe"));
  const PowerModeSnapshot before = read_power_modes(*guarded);
  {
    PowerModeGuard guard(journal, guarded, PowerModeGuard::Options{.watch_effective_mode = false});
    const std::string text = guard.describe(PowerModeRequest{PowerMode::BestPerformance, PowerMode::BestPerformance});
    std::printf("dry run:\n%s", text.c_str());
    VI_CHECK(text.find("power mode (AC)") != std::string::npos);
    VI_CHECK(text.find("power mode (DC)") != std::string::npos);
    VI_CHECK(!guard.active());
  }  // the destructor must not restore anything either
  VI_CHECK_EQ(guarded->set_attempts, 0);
  VI_CHECK(!journal.has_pending());
  const PowerModeSnapshot after = read_power_modes(*guarded);
  VI_CHECK(before.ac == after.ac);
  VI_CHECK(before.dc == after.dc);
}

VI_TEST(power_mode_guard_records_effective_mode_notifications) {
  // A guard that drives the file-backed FAKE PowerApi (the system power mode is never set) with the REAL
  // effective-power-mode watch: registering for the notification only reads, and its first callback reports the
  // current effective mode (MS Learn: PowerRegisterForEffectivePowerModeNotifications).
  const auto dir = fresh_dir(L"watch");
  const auto file = dir / L"fake_power_mode.txt";
  VI_REQUIRE(FilePowerApi::init(file, PowerMode::Balanced, PowerMode::Balanced));
  auto fake = std::make_shared<FilePowerApi>(file);
  vi::UndoJournal journal(dir / L"journal");
  {
    PowerModeGuard guard(journal, fake);  // Options{}: watch_effective_mode = true
    VI_REQUIRE(guard.apply(PowerModeRequest{PowerMode::BestPerformance, std::nullopt}).has_value());
    VI_CHECK(fake->side(0) == to_guid(PowerMode::BestPerformance));
    // Bounded wait for the asynchronous first callback (correctness, not timing: any delay up to 10 s passes).
    std::vector<EffectiveModeChange> seen;
    for (int i = 0; i < 500 && seen.empty(); ++i) {
      seen = guard.effective_mode_changes();
      if (seen.empty()) Sleep(20);
    }
    VI_CHECK(guard.restore().has_value());
    const auto kept = guard.effective_mode_changes();  // survives the end of the watch
    VI_REQUIRE(!kept.empty());
    VI_CHECK(kept.size() >= seen.size());
    for (const auto& c : kept) {
      std::printf("effective power mode notification: %s (%d)\n", c.name.c_str(), c.mode);
      VI_CHECK(c.mode >= 0);
      VI_CHECK(c.unix_ms > 0);
    }
  }
  VI_CHECK(!journal.has_pending());
  VI_CHECK(fake->side(0) == to_guid(PowerMode::Balanced));
}

VI_TEST(power_mode_set_restore_opt_in) {
  if (!power_mode_writes_allowed())
    VI_SKIP("set/restore of the system power mode runs only with VI_TEST_ALLOW_POWER_MODE=1 (owner opt-in)");
  auto api = system_power_api();
  const PowerModeSnapshot original = read_power_modes(*api);
  VI_REQUIRE(original.ac.has_value());
  vi::UndoJournal journal(fresh_dir(L"set_restore"));
  {
    PowerModeGuard guard(journal, api);
    auto r = guard.apply(PowerModeRequest{PowerMode::BestPerformance, std::nullopt});
    if (!r) std::printf("apply: %s\n", to_string(r.error()).c_str());
    VI_CHECK(r.has_value());
    VI_CHECK(guard.achieved().ac == to_guid(PowerMode::BestPerformance));
    for (const auto& c : guard.effective_mode_changes()) std::printf("effective mode: %s\n", c.name.c_str());
    VI_CHECK(guard.restore().has_value());
  }
  VI_CHECK(!journal.has_pending());
  VI_CHECK(read_power_modes(*api).ac == original.ac);
}
