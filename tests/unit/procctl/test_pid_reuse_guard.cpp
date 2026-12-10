// test_procctl_pid_reuse_guard: an identity with a stale create_time is refused everywhere (open, query, apply,
// restore, watch); an exited process is refused; ancestor chains reject parents that started after the child.
#include <cstdio>

#include "procctl_test_support.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/procctl/procctl.h"

using namespace vi::procctl;
using namespace vi::procctl::testing;

VI_TEST(pid_reuse_stale_create_time_is_refused) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const ProcessState original = reported_state(c->request());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  for (uint64_t stale_ct : {id->create_time - 1, id->create_time + 1}) {
    ProcessIdentity stale = *id;
    stale.create_time = stale_ct;
    auto h = open_process(stale, Tier::T1_QueryLimited);
    VI_REQUIRE(!h.has_value());
    VI_CHECK(h.error().code == Errc::pid_reused);
    auto q = query_state(stale);
    VI_CHECK(!q.has_value() && q.error().code == Errc::pid_reused);

    vi::UndoJournal journal(fresh_dir(L"stale"));
    KnobRequest req;
    req.priority = PriorityChoice::AboveNormal;
    req.cpu_sets = CpuSetChoice::EOnly;
    const KnobResult r = apply(stale, req, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
    VI_CHECK(r.error.code == Errc::pid_reused);
    for (const auto& k : r.knobs) VI_CHECK(!k.attempted);
    VI_CHECK(!journal.has_pending());  // refused before the journal record: nothing to undo

    ExitWatcher w(stale, WatchMode::PollToolhelp, std::chrono::milliseconds(10));
    VI_CHECK(w.poll() == WatchStatus::Exited);  // the process this identity named is gone
    auto gm = query_game_mode(stale);
    VI_CHECK(!gm.has_value() && gm.error().code == Errc::pid_reused);
    auto close = request_close(stale);
    VI_CHECK(!close.has_value() && close.error().code == Errc::pid_reused);
  }
  // An unknown create_time cannot be checked, so it is refused too.
  ProcessIdentity unknown = *id;
  unknown.create_time = 0;
  auto h = open_process(unknown, Tier::T1_QueryLimited);
  VI_CHECK(!h.has_value() && h.error().code == Errc::invalid_request);
  VI_CHECK(same_values(reported_state(c->request()), original));
}

VI_TEST(pid_reuse_restore_skips_a_reused_pid) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  const ProcessState original = reported_state(c->request());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  // A journal entry for "the same PID, but another process" (as after a reboot or PID reuse) must not touch the child.
  vi::JournalEntry e;
  e.id = 1;
  e.kind = std::string(kJournalKindProcessState);
  ProcessIdentity other = *id;
  other.create_time = id->create_time - 12345;
  ProcessState before;
  before.priority_class = static_cast<uint32_t>(IDLE_PRIORITY_CLASS);
  e.key = identity_key(other);
  e.before = vi::json::Value::object();
  e.before["pid"] = other.pid;
  e.before["create_time"] = other.create_time;
  e.before["max_tier"] = 3;
  e.before["state"] = to_json(before);
  auto r = restore_process_state(e);
  VI_REQUIRE(r.has_value());
  VI_CHECK(*r == RestoreOutcome::SkippedPidReused);
  VI_CHECK(same_values(reported_state(c->request()), original));
}

namespace {
vi::JournalEntry priority_record(const ProcessIdentity& who, uint32_t before_priority) {
  vi::JournalEntry e;
  e.id = 1;
  e.kind = std::string(kJournalKindProcessState);
  e.key = identity_key(who);
  ProcessState before;
  before.priority_class = before_priority;
  e.before = vi::json::Value::object();
  e.before["pid"] = who.pid;
  e.before["create_time"] = who.create_time;
  e.before["max_tier"] = 3;
  e.before["state"] = to_json(before);
  return e;
}
}  // namespace

VI_TEST(pid_reuse_restore_identifies_through_t1_before_the_write_tier) {
  // After a reboot a journaled PID usually names an unrelated process, often one that denies the write tier (a SYSTEM
  // service). The restore must recognise it through a T1 handle and skip it, instead of failing on the write open.
  // Stand-in: a child whose DACL grants this user only the T1 rights.
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get(), {}, access_mask(Tier::T1_QueryLimited));
  VI_REQUIRE(c);
  const ProcessState original = reported_state(c->request());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  VI_REQUIRE(!open_process(*id, Tier::T3_SetInformation).has_value());  // the write tier really is denied

  ProcessIdentity earlier = *id;
  earlier.create_time = id->create_time - 777;  // "the process that had this PID before the reboot"
  auto skipped = restore_process_state(priority_record(earlier, IDLE_PRIORITY_CLASS));
  VI_REQUIRE(skipped.has_value());
  VI_CHECK(*skipped == RestoreOutcome::SkippedPidReused);

  // The SAME process, still denying the write tier: a real failure, reported (the record would stay pending).
  auto denied = restore_process_state(priority_record(*id, IDLE_PRIORITY_CLASS));
  VI_REQUIRE(!denied.has_value());
  VI_CHECK(denied.error().code == Errc::access_denied);
  VI_CHECK(same_values(reported_state(c->request()), original));

  // The SAME process whose journaled field already holds its "before" value (e.g. a change whose setter failed): the
  // T1 read shows nothing to write, so the record is Restored without ever opening the (denied) write tier.
  VI_REQUIRE(original.priority_class.has_value());
  auto already = restore_process_state(priority_record(*id, *original.priority_class));
  if (!already) std::printf("restore of an already-restored record: %s\n", to_string(already.error()).c_str());
  VI_REQUIRE(already.has_value());
  VI_CHECK(*already == RestoreOutcome::Restored);
  VI_CHECK(same_values(reported_state(c->request()), original));

  // A process that refuses even T1 cannot be identified: still listed by Toolhelp, so the restore reports the error
  // instead of guessing.
  auto c0 = Child::spawn(dummy_exe(), job.get(), {}, static_cast<uint32_t>(SYNCHRONIZE));
  VI_REQUIRE(c0);
  VI_REQUIRE(c0->request().is_object());
  ProcessIdentity unknown;
  unknown.pid = c0->pid();
  unknown.create_time = 1;  // never the real value
  auto blind = restore_process_state(priority_record(unknown, IDLE_PRIORITY_CLASS));
  VI_REQUIRE(!blind.has_value());
  VI_CHECK(blind.error().code == Errc::access_denied);
}

VI_TEST(pid_reuse_exited_process_is_refused) {
  TestJob job;
  auto c = Child::spawn(dummy_exe(), job.get());
  VI_REQUIRE(c);
  VI_REQUIRE(c->request().is_object());
  auto id = identify(c->pid());
  VI_REQUIRE(id.has_value());
  c->close_stdin();
  VI_REQUIRE(c->wait_exit(std::chrono::seconds(30)));
  c->close_process_handle();
  vi::UndoJournal journal(fresh_dir(L"exited"));
  KnobRequest req;
  req.priority = PriorityChoice::AboveNormal;
  const KnobResult r = apply(*id, req, ApplyPolicy{Tier::T3_SetInformation, false, &journal});
  // Exited, or (rarely) the PID was already reused: never applied either way.
  VI_CHECK(r.error.code == Errc::not_found || r.error.code == Errc::pid_reused);
  VI_CHECK(!journal.has_pending());
  ExitWatcher w(*id, WatchMode::PollToolhelp, std::chrono::milliseconds(10));
  VI_CHECK(w.poll() == WatchStatus::Exited);
}

VI_TEST(pid_reuse_ancestor_chain_rejects_later_parents) {
  auto info = [](uint32_t pid, uint32_t parent, uint64_t ct) {
    ProcessInfo p;
    p.identity.pid = pid;
    p.identity.create_time = ct;
    p.identity.image_name = L"x.exe";
    p.parent_pid = parent;
    return p;
  };
  ProcessIdentity child;
  child.pid = 100;
  child.create_time = 1000;
  // Valid chain 100 <- 200 <- 300; 300's parent 400 started later (PID reuse): the walk stops there.
  std::vector<ProcessInfo> snap = {info(100, 200, 1000), info(200, 300, 900), info(300, 400, 800), info(400, 0, 5000)};
  auto chain = ancestors(child, snap);
  VI_REQUIRE(chain.size() == 2);
  VI_CHECK_EQ(chain[0].pid, 200u);
  VI_CHECK_EQ(chain[1].pid, 300u);
  // The direct parent started after the child: no ancestors at all.
  std::vector<ProcessInfo> reused = {info(100, 200, 1000), info(200, 0, 1001)};
  VI_CHECK(ancestors(child, reused).empty());
  // Equal creation times (one clock update) are accepted.
  std::vector<ProcessInfo> same_tick = {info(100, 200, 1000), info(200, 0, 1000)};
  VI_CHECK_EQ(ancestors(child, same_tick).size(), static_cast<size_t>(1));
  // Unknown parent create_time stops the walk; so does a cycle.
  std::vector<ProcessInfo> unknown = {info(100, 200, 1000), info(200, 0, 0)};
  VI_CHECK(ancestors(child, unknown).empty());
  std::vector<ProcessInfo> cycle = {info(100, 200, 1000), info(200, 100, 900)};
  VI_CHECK_EQ(ancestors(child, cycle).size(), static_cast<size_t>(1));
  // The snapshot entry must be the same process as the identity.
  ProcessIdentity stale = child;
  stale.create_time = 999;
  VI_CHECK(ancestors(stale, snap).empty());
  // descendants() uses the same validated chains.
  ProcessIdentity p300;
  p300.pid = 300;
  p300.create_time = 800;
  auto desc = descendants(p300, snap);
  VI_CHECK_EQ(desc.size(), static_cast<size_t>(2));
  ProcessIdentity p400;
  p400.pid = 400;
  p400.create_time = 5000;
  VI_CHECK(descendants(p400, snap).empty());
}
