// test_procctl_journal_recovery: a helper child records, applies (fake PowerApi + background shaping of a
// test-spawned dummy), then calls TerminateProcess on itself — so neither destructors nor atexit handlers run
// (std::exit would run them and prove nothing). restore_all() then restores the fake power state and the dummy's
// process state; a torn last line in journal.jsonl is ignored.
#include <cstdio>
#include <fstream>

#include "procctl_test_support.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/power_mode.h"
#include "vi/procctl/procctl.h"

using namespace vi::procctl;
using namespace vi::procctl::testing;

VI_TEST(journal_recovery_after_terminate_process_crash) {
  const auto dir = fresh_dir(L"crash");
  const auto journal_dir = dir / L"journal";
  const auto power_file = dir / L"fake_power_mode.txt";
  VI_REQUIRE(FilePowerApi::init(power_file, PowerMode::Balanced, PowerMode::BestEfficiency));
  auto fake = std::make_shared<FilePowerApi>(power_file);
  const auto ac0 = fake->side(0);
  const auto dc0 = fake->side(1);
  VI_REQUIRE(ac0 && dc0);

  TestJob job;
  auto dummy = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(dummy);
  const ProcessState original = reported_state(dummy->request());
  auto dummy_id = identify(dummy->pid());
  VI_REQUIRE(dummy_id.has_value());

  const std::wstring args = L"--journal-crash \"" + journal_dir.wstring() + L"\" \"" + power_file.wstring() + L"\" " +
                            std::to_wstring(dummy_id->pid) + L" " + std::to_wstring(dummy_id->create_time);
  auto crasher = Child::spawn(child_exe(), job.get(), args);
  VI_REQUIRE(crasher);
  const auto line = crasher->read_line(std::chrono::seconds(60));
  VI_REQUIRE(line.has_value());
  VI_CHECK_EQ(*line, std::string("applied 1"));
  VI_REQUIRE(crasher->wait_exit(std::chrono::seconds(60)));
  DWORD code = 0;
  VI_CHECK(GetExitCodeProcess(crasher->process(), &code));
  VI_CHECK_EQ(code, static_cast<DWORD>(3));  // TerminateProcess(GetCurrentProcess(), 3)

  // The crash left the changes in place: no destructor restored anything.
  VI_CHECK(fake->side(0) == to_guid(PowerMode::BestPerformance));
  VI_CHECK(fake->side(1) == to_guid(PowerMode::BestPerformance));
  const ProcessState shaped = reported_state(dummy->request());
  VI_CHECK(!same_values(shaped, original));
  VI_CHECK(shaped.priority_class == static_cast<uint32_t>(BELOW_NORMAL_PRIORITY_CLASS));

  // A torn last line (a crash in the middle of a later record()) must be ignored.
  const auto file = journal_dir / L"journal.jsonl";
  {
    std::ofstream o(file, std::ios::binary | std::ios::app);
    o << R"({"v":1,"op":"record","id":99,"kind":"power_mode","key":"user_configured_power_mode","before":{"ac":"0)";
  }

  vi::UndoJournal journal(journal_dir);
  VI_CHECK(journal.torn_tail().has_value());
  const auto pending = journal.pending();
  VI_REQUIRE(pending.size() == 2);
  VI_CHECK_EQ(pending[0].kind, std::string(kJournalKindPowerMode));      // recorded first ...
  VI_CHECK_EQ(pending[1].kind, std::string(kJournalKindProcessState));   // ... then the shaping
  VI_CHECK_EQ(pending[1].key, identity_key(*dummy_id));
  register_power_mode_restorer(journal, fake);
  register_process_state_restorer(journal);
  const auto results = journal.restore_all();
  VI_REQUIRE(results.size() == 2);
  for (const auto& r : results) {
    if (!r.ok) std::printf("restore %s failed: %s\n", r.kind.c_str(), r.message.c_str());
    VI_CHECK(r.ok);
  }
  VI_CHECK(!journal.has_pending());
  VI_CHECK(fake->side(0) == ac0);
  VI_CHECK(fake->side(1) == dc0);
  VI_CHECK(same_values(reported_state(dummy->request()), original));
}

VI_TEST(journal_recovery_guard_journals_before_set_and_restores) {
  const auto dir = fresh_dir(L"guard");
  const auto power_file = dir / L"fake_power_mode.txt";
  VI_REQUIRE(FilePowerApi::init(power_file, PowerMode::BestEfficiency, PowerMode::Balanced));
  auto fake = std::make_shared<FilePowerApi>(power_file);
  vi::UndoJournal journal(dir / L"journal");
  bool journaled_before_every_set = true;
  fake->on_set = [&] {
    bool found = false;
    for (const auto& e : journal.pending()) found = found || e.kind == kJournalKindPowerMode;
    journaled_before_every_set = journaled_before_every_set && found;
  };

  {
    PowerModeGuard guard(journal, fake, PowerModeGuard::Options{.watch_effective_mode = false});
    const std::string dry = guard.describe(PowerModeRequest{PowerMode::BestPerformance, std::nullopt});
    VI_CHECK(dry.find("best_efficiency") != std::string::npos && dry.find("best_performance") != std::string::npos);
    VI_CHECK_EQ(fake->set_calls, 0);
    VI_REQUIRE(guard.apply(PowerModeRequest{PowerMode::BestPerformance, std::nullopt}).has_value());
    VI_CHECK(guard.active());
    VI_CHECK(fake->side(0) == to_guid(PowerMode::BestPerformance));
    VI_CHECK(fake->side(1) == to_guid(PowerMode::Balanced));  // DC was not requested
    VI_CHECK(guard.achieved().ac == to_guid(PowerMode::BestPerformance));
    VI_CHECK(journal.has_pending());
    VI_CHECK(!guard.apply(PowerModeRequest{PowerMode::Balanced, std::nullopt}).has_value());  // one apply per guard
    VI_CHECK(guard.restore().has_value());
    VI_CHECK(!guard.active());
    VI_CHECK(fake->side(0) == to_guid(PowerMode::BestEfficiency));
    VI_CHECK(!journal.has_pending());
  }
  {
    // The destructor restores what apply() changed.
    PowerModeGuard guard(journal, fake, PowerModeGuard::Options{.watch_effective_mode = false});
    VI_REQUIRE(guard.apply(PowerModeRequest{std::nullopt, PowerMode::BestEfficiency}).has_value());
    VI_CHECK(fake->side(1) == to_guid(PowerMode::BestEfficiency));
  }
  VI_CHECK(fake->side(1) == to_guid(PowerMode::Balanced));
  VI_CHECK(!journal.has_pending());
  VI_CHECK(journaled_before_every_set);
  VI_CHECK(fake->set_calls >= 4);

  // A set that fails without changing anything (e.g. if the call needed elevation): the record is closed at once,
  // so the journal is not left with an entry whose restore would fail forever.
  {
    fake->fail_set = ERROR_ACCESS_DENIED;
    PowerModeGuard guard(journal, fake, PowerModeGuard::Options{.watch_effective_mode = false});
    auto r = guard.apply(PowerModeRequest{PowerMode::BestPerformance, std::nullopt});
    VI_CHECK(!r.has_value() && r.error().code == Errc::access_denied);
    VI_CHECK(!guard.active());
    VI_CHECK(!journal.has_pending());
    VI_CHECK(fake->side(0) == to_guid(PowerMode::BestEfficiency));
    fake->fail_set = 0;
  }

  // A side that cannot be read cannot be restored: apply refuses and sets nothing.
  fake->fail_get_ac = ERROR_ACCESS_DENIED;
  const int sets = fake->set_calls;
  PowerModeGuard guard(journal, fake, PowerModeGuard::Options{.watch_effective_mode = false});
  auto r = guard.apply(PowerModeRequest{PowerMode::BestPerformance, std::nullopt});
  VI_CHECK(!r.has_value());
  VI_CHECK_EQ(fake->set_calls, sets);
  VI_CHECK(!journal.has_pending());
}

VI_TEST(journal_recovery_knob_record_precedes_change) {
  // The process_state record written by apply() carries the BEFORE state of exactly the knobs that change.
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const ProcessState original = reported_state(c->request());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  vi::UndoJournal journal(fresh_dir(L"knob_record"));
  KnobRequest req;
  req.priority = PriorityChoice::AboveNormal;
  const KnobResult r = apply(*id, req, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
  VI_REQUIRE(r.all_ok());
  const auto pending = journal.pending();
  VI_REQUIRE(pending.size() == 1);
  VI_CHECK_EQ(pending[0].kind, std::string(kJournalKindProcessState));
  VI_CHECK_EQ(pending[0].key, identity_key(*id));
  const auto* st = pending[0].before.find("state");
  VI_REQUIRE(st);
  auto before = state_from_json(*st);
  VI_REQUIRE(before.has_value());
  VI_CHECK(before->priority_class == original.priority_class);
  VI_CHECK(!before->default_cpu_sets.has_value());  // not changed, not recorded
  VI_CHECK(restore(r, journal).has_value());
  VI_CHECK(same_values(reported_state(c->request()), original));
}
