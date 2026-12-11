#include <windows.h>
#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>
#include <numeric>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/core/timer.h"
#include "vi/runtime/job_system.h"
#include "vi/runtime/mpmc_queue.h"
#include "vi/runtime/thread_policy.h"
#include "vi/runtime/topology.h"

using namespace vi::runtime;

// Jobs run on worker threads, so they never call VI_CHECK / VI_REQUIRE directly (a VI_REQUIRE throw must not escape
// a worker); they record into atomics that the test thread checks afterwards.

namespace {
void busy_ns(int64_t ns) {
  const int64_t end = vi::qpc_now() + static_cast<int64_t>(static_cast<double>(ns) * static_cast<double>(vi::qpc_frequency()) / 1e9);
  while (vi::qpc_now() < end) _mm_pause();
}
bool starts_with(const std::wstring& s, const wchar_t* p) { return s.rfind(p, 0) == 0; }
// Waits WITHOUT helping (unlike JobSystem::wait), so every job is guaranteed to run on a worker thread.
bool wait_without_helping(const JobCounter& c, int timeout_ms = 30'000) {
  for (int i = 0; i < timeout_ms && !c.done(); ++i) Sleep(1);
  return c.done();
}
// Number of CPU sets of EfficiencyClass `ec` that a thread selecting them may currently run on (-1 on API error).
// SYSTEM_CPU_SET_INFORMATION docs: threads run on the home processor of one of their CPU sets "unless the CPU Set is
// parked for thermal or power management reasons or assigned for exclusive use to another application"; when ALL of
// a thread's sets are parked the OS reassigns it to other processors. Measured on the target machine under load
// (Balanced / better-battery mode): with >= 1 E-core set unparked 100% of background samples ran on E-cores, with all
// four parked 0% did - so samples taken while the whole class is unavailable say nothing about the job system.
int available_cpu_sets_of_class(uint8_t ec) {
  thread_local std::vector<std::byte> buf(4096);
  ULONG len = 0;
  while (!GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buf.data()),
                                     static_cast<ULONG>(buf.size()), &len, GetCurrentProcess(), 0)) {
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || len <= buf.size()) return -1;
    buf.resize(len);
  }
  constexpr size_t kHeader = offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet);
  int n = 0;
  for (size_t off = 0; off + kHeader <= len;) {
    SYSTEM_CPU_SET_INFORMATION r{};
    std::memcpy(&r, buf.data() + off, std::min<size_t>(sizeof r, len - off));
    if (r.Size < kHeader || r.Size > len - off) break;
    if (r.Type == CpuSetInformation && r.CpuSet.EfficiencyClass == ec) {
      const auto f = r.CpuSet.AllFlags;
      const bool parked = (f & SYSTEM_CPU_SET_INFORMATION_PARKED) != 0;
      const bool taken = (f & SYSTEM_CPU_SET_INFORMATION_ALLOCATED) && !(f & SYSTEM_CPU_SET_INFORMATION_ALLOCATED_TO_TARGET_PROCESS);
      if (!parked && !taken) ++n;
    }
    off += r.Size;
  }
  return n;
}
}  // namespace

VI_TEST(mpmc_queue_concurrent_exactly_once) {
  MpmcQueue<uint64_t> q(1024);
  VI_CHECK_EQ(q.capacity(), size_t{1024});
  bool threw = false;
  try {
    MpmcQueue<uint64_t> bad(1000);
  } catch (const std::invalid_argument&) {
    threw = true;
  }
  VI_CHECK(threw);
  constexpr int kProducers = 3, kConsumers = 3;
  constexpr uint64_t kPer = 100'000;
  std::atomic<uint64_t> sum{0}, count{0};
  std::atomic<int> producers_done{0};
  std::vector<std::thread> ts;
  for (int p = 0; p < kProducers; ++p)
    ts.emplace_back([&, p] {
      for (uint64_t i = 0; i < kPer; ++i) {
        const uint64_t v = static_cast<uint64_t>(p) * kPer + i + 1;
        while (!q.try_push(v)) std::this_thread::yield();
      }
      producers_done.fetch_add(1);
    });
  for (int c = 0; c < kConsumers; ++c)
    ts.emplace_back([&] {
      uint64_t v;
      for (;;) {
        if (q.try_pop(v)) {
          sum.fetch_add(v, std::memory_order_relaxed);
          count.fetch_add(1, std::memory_order_relaxed);
        } else if (producers_done.load() == kProducers && q.approx_empty()) {
          if (!q.try_pop(v)) break;
          sum.fetch_add(v, std::memory_order_relaxed);
          count.fetch_add(1, std::memory_order_relaxed);
        } else {
          std::this_thread::yield();
        }
      }
    });
  for (auto& t : ts) t.join();
  const uint64_t n = kProducers * kPer;
  VI_CHECK_EQ(count.load(), n);
  VI_CHECK_EQ(sum.load(), n * (n + 1) / 2);
  uint64_t v;
  VI_CHECK(!q.try_pop(v));
}

VI_TEST(job_million_small_jobs_sum) {
  JobSystem js;
  VI_CHECK(js.performance_worker_count() >= 1);
  VI_CHECK(js.background_worker_count() >= 1);
  constexpr uint64_t n = 1'000'000;
  std::atomic<uint64_t> sum{0};
  JobCounter c;
  for (uint64_t i = 0; i < n; ++i) js.submit([&sum, i] { sum.fetch_add(i, std::memory_order_relaxed); }, JobPriority::Normal, &c);
  js.wait(c);
  VI_CHECK_EQ(c.pending(), int64_t{0});
  VI_CHECK_EQ(sum.load(), n * (n - 1) / 2);
  const auto st = js.stats();
  VI_CHECK_EQ(st.executed_performance + st.executed_by_helpers + st.ran_inline_queue_full, n);
  VI_CHECK_EQ(st.executed_background, uint64_t{0});  // Normal work never lands on the background pool
  VI_INFO("1e6 jobs: perf=%llu helpers=%llu inline(queue full)=%llu stolen=%llu",
          static_cast<unsigned long long>(st.executed_performance), static_cast<unsigned long long>(st.executed_by_helpers),
          static_cast<unsigned long long>(st.ran_inline_queue_full), static_cast<unsigned long long>(st.stolen));
}

VI_TEST(job_all_priorities_complete) {
  JobSystem js;
  std::atomic<int> crit{0}, norm{0}, bg{0}, spill{0};
  JobCounter c;
  for (int i = 0; i < 5000; ++i) {
    js.submit([&] { crit.fetch_add(1); }, JobPriority::Critical, &c);
    js.submit([&] { norm.fetch_add(1); }, JobPriority::Normal, &c);
    js.submit([&] { bg.fetch_add(1); }, JobPriority::Background, &c);
    js.submit([&] { spill.fetch_add(1); }, JobPriority::Normal, &c, JobFlags::AllowEfficiencySpill);
  }
  js.wait(c);
  VI_CHECK_EQ(crit.load(), 5000);
  VI_CHECK_EQ(norm.load(), 5000);
  VI_CHECK_EQ(bg.load(), 5000);
  VI_CHECK_EQ(spill.load(), 5000);
}

VI_TEST(job_nested_spawn_and_wait_inside_workers) {
  JobSystem js;
  constexpr int kOuter = 64, kInner = 64;
  std::atomic<int> inner{0}, bad{0};
  JobCounter outer;
  for (int o = 0; o < kOuter; ++o) {
    js.submit(
        [&js, &inner, &bad] {
          JobCounter mine;  // waited on inside the worker: must help, not block
          for (int i = 0; i < kInner; ++i) js.submit([&inner] { inner.fetch_add(1); }, JobPriority::Normal, &mine);
          js.wait(mine);
          if (mine.pending() != 0) bad.fetch_add(1);
        },
        JobPriority::Normal, &outer);
  }
  js.wait(outer);
  VI_CHECK_EQ(inner.load(), kOuter * kInner);
  VI_CHECK_EQ(bad.load(), 0);

  // Recursive divide-and-conquer sum (deep nesting: every level waits on its children).
  struct Rec {
    static uint64_t sum(JobSystem& js, uint64_t lo, uint64_t hi) {
      if (hi - lo <= 64) {
        uint64_t s = 0;
        for (uint64_t i = lo; i < hi; ++i) s += i;
        return s;
      }
      const uint64_t mid = lo + (hi - lo) / 2;
      uint64_t left = 0, right = 0;
      JobCounter c;
      js.submit([&] { left = sum(js, lo, mid); }, JobPriority::Normal, &c);
      right = sum(js, mid, hi);
      js.wait(c);
      return left + right;
    }
  };
  const uint64_t n = 1u << 16;
  VI_CHECK_EQ(Rec::sum(js, 0, n), n * (n - 1) / 2);
}

VI_TEST(job_parallel_for_covers_range_exactly_once) {
  JobSystem js;
  const size_t n = 1'000'003;
  std::vector<uint32_t> hits(n, 0);
  js.parallel_for(0, n, 997, [&](size_t b, size_t e) {
    for (size_t i = b; i < e; ++i) hits[i] += 1;
  });
  VI_CHECK(std::all_of(hits.begin(), hits.end(), [](uint32_t h) { return h == 1; }));
  // Degenerate shapes.
  std::atomic<size_t> calls{0}, covered{0};
  js.parallel_for(5, 5, 10, [&](size_t, size_t) { calls.fetch_add(1); });
  VI_CHECK_EQ(calls.load(), size_t{0});
  js.parallel_for(0, 10, 0, [&](size_t b, size_t e) { covered.fetch_add(e - b); });  // grain 0 -> 1
  VI_CHECK_EQ(covered.load(), size_t{10});
  calls = 0;
  js.parallel_for(0, 7, 1000, [&](size_t b, size_t e) {
    calls.fetch_add(1);
    covered.fetch_add(e - b);
  });
  VI_CHECK_EQ(calls.load(), size_t{1});
  // Background and spill variants.
  std::atomic<uint64_t> s{0};
  js.parallel_for(0, 10000, 100, [&](size_t b, size_t e) { for (size_t i = b; i < e; ++i) s.fetch_add(i); }, JobPriority::Background);
  VI_CHECK_EQ(s.load(), uint64_t{10000} * 9999 / 2);
  s = 0;
  js.parallel_for(0, 10000, 100, [&](size_t b, size_t e) { for (size_t i = b; i < e; ++i) s.fetch_add(i); }, JobPriority::Normal,
                  JobFlags::AllowEfficiencySpill);
  VI_CHECK_EQ(s.load(), uint64_t{10000} * 9999 / 2);
}

VI_TEST(job_exceptions_propagate_after_all_jobs_finish) {
  JobSystem js;
  std::atomic<int> ran{0};
  bool caught = false;
  try {
    js.parallel_for(0, 1000, 10, [&](size_t b, size_t) {
      ran.fetch_add(1);
      if (b == 500) throw std::runtime_error("chunk 500 failed");
    });
  } catch (const std::runtime_error& e) {
    caught = std::string(e.what()) == "chunk 500 failed";
  }
  VI_CHECK(caught);
  VI_CHECK_EQ(ran.load(), 100);  // every chunk still executed

  // Counter is reusable after the exception was consumed; heap-stored (non-trivial) callables work too.
  JobCounter c;
  auto text = std::make_shared<std::string>("payload");
  std::atomic<size_t> len{0};
  js.submit([text, &len] { len.store(text->size()); }, JobPriority::Normal, &c);
  js.submit([] { throw std::logic_error("first"); }, JobPriority::Background, &c);
  bool caught2 = false;
  try {
    js.wait(c);
  } catch (const std::logic_error&) {
    caught2 = true;
  }
  VI_CHECK(caught2);
  VI_CHECK_EQ(len.load(), size_t{7});
  js.submit([&len] { len.store(1); }, JobPriority::Normal, &c);
  js.wait(c);  // must not rethrow the old exception
  VI_CHECK_EQ(len.load(), size_t{1});
  // Uncounted throwing job: logged + counted, never crashes the worker.
  JobCounter after;
  js.submit([] { throw 42; });
  js.submit([] {}, JobPriority::Normal, &after);
  js.wait(after);
  for (int i = 0; i < 1000 && js.stats().unhandled_exceptions == 0; ++i) Sleep(1);
  VI_CHECK_EQ(js.stats().unhandled_exceptions, uint64_t{1});
}

VI_TEST(job_stress_randomized_waits) {
  JobSystem js;
  std::mt19937_64 rng(12345);
  std::atomic<uint64_t> executed{0}, nested{0};
  JobCounter c;
  constexpr int kJobs = 3000;
  for (int i = 0; i < kJobs; ++i) {
    const int kind = static_cast<int>(rng() % 6);
    const int64_t spin = static_cast<int64_t>(rng() % 40'000);  // 0..40 us of work
    const JobPriority prio = kind == 0 ? JobPriority::Critical : kind == 1 ? JobPriority::Background : JobPriority::Normal;
    const JobFlags fl = kind == 2 ? JobFlags::AllowEfficiencySpill : JobFlags::None;
    js.submit(
        [&, kind, spin] {
          busy_ns(spin);
          if (kind == 3) Sleep(0);
          if (kind == 4) {  // nested fan-out with a wait inside the job
            JobCounter inner;
            for (int k = 0; k < 4; ++k) js.submit([&nested] { nested.fetch_add(1); }, JobPriority::Normal, &inner);
            js.wait(inner);
          }
          executed.fetch_add(1);
        },
        prio, &c, fl);
    if (i % 500 == 499) {  // the submitter also waits at random points
      JobCounter mid;
      js.submit([] { busy_ns(10'000); }, JobPriority::Normal, &mid);
      js.wait(mid);
    }
  }
  js.wait(c);
  VI_CHECK_EQ(executed.load(), uint64_t{kJobs});
  uint64_t expect_nested = 0;
  rng.seed(12345);
  for (int i = 0; i < kJobs; ++i) {
    const int kind = static_cast<int>(rng() % 6);
    (void)rng();
    if (kind == 4) expect_nested += 4;
  }
  VI_CHECK_EQ(nested.load(), expect_nested);
}

VI_TEST(job_shutdown_drain_runs_pending_work) {
  std::atomic<int> ran{0}, spawned{0};
  JobCounter c;
  {
    JobSystem js;
    for (int i = 0; i < 2000; ++i) {
      js.submit(
          [&, i] {
            busy_ns(20'000);
            if (i % 100 == 0)  // jobs spawned while draining must also run
              js.submit([&] { spawned.fetch_add(1); });
            ran.fetch_add(1);
          },
          i % 3 == 0 ? JobPriority::Background : JobPriority::Normal, &c);
    }
    js.shutdown(JobSystem::ShutdownMode::Drain);
    VI_CHECK(!js.running());
    VI_CHECK_EQ(ran.load(), 2000);
    VI_CHECK_EQ(spawned.load(), 20);
    VI_CHECK(c.done());
    // After shutdown, submit runs synchronously.
    std::atomic<int> late{0};
    JobCounter lc;
    js.submit([&] { late.store(1); }, JobPriority::Normal, &lc);
    VI_CHECK_EQ(late.load(), 1);
    js.wait(lc);
    js.shutdown();  // idempotent
  }
  // Destructor path with pending work (implicit Drain).
  std::atomic<int> ran2{0};
  {
    JobSystem js;
    for (int i = 0; i < 500; ++i) js.submit([&] { busy_ns(10'000); ran2.fetch_add(1); }, JobPriority::Background);
  }
  VI_CHECK_EQ(ran2.load(), 500);
}

VI_TEST(job_shutdown_cancel_discards_unstarted_work) {
  std::atomic<int> ran{0};
  std::atomic<bool> release{false};
  JobCounter c;
  JobSystem js;
  constexpr int kJobs = 4000;
  auto keep = std::make_shared<int>(0);  // heap-stored callables must be destroyed when discarded
  // Deterministic regardless of machine load: every job blocks until `release`, which is set only after
  // shutdown(Cancel) has switched the state (running() == false). The releaser's acquire of that state
  // happens-before each job's acquire of `release`, so a worker finishing its job then sees Cancelling and stops:
  // at most one job per performance worker can run (the submitter never helps; Normal never runs on background).
  for (int i = 0; i < kJobs; ++i)
    js.submit([&ran, &release, keep] {
      while (!release.load(std::memory_order_acquire)) _mm_pause();
      ran.fetch_add(1);
    }, JobPriority::Normal, &c);
  std::thread releaser([&] {
    while (js.running()) Sleep(1);
    release.store(true, std::memory_order_release);
  });
  js.shutdown(JobSystem::ShutdownMode::Cancel);
  releaser.join();
  VI_CHECK(c.done());
  VI_CHECK_EQ(static_cast<uint64_t>(ran.load()) + c.cancelled(), uint64_t{kJobs});
  VI_CHECK(ran.load() <= static_cast<int>(js.performance_worker_count()));
  VI_CHECK(c.cancelled() >= uint64_t{kJobs} - js.performance_worker_count());
  VI_CHECK_EQ(keep.use_count(), 1L);  // every queued copy was destroyed (no leak)
}

VI_TEST(job_shutdown_with_cross_pool_waits_does_not_deadlock) {
  // Performance jobs that spawn Background work and wait on it while shutdown is in progress: the background
  // workers may already have exited, so wait() must be able to run that work itself.
  for (auto mode : {JobSystem::ShutdownMode::Drain, JobSystem::ShutdownMode::Cancel}) {
    std::atomic<int> inner{0}, outer{0};
    JobCounter c;
    {
      JobSystem js;
      for (int i = 0; i < 200; ++i) {
        js.submit([&] {
          busy_ns(20'000);
          JobCounter mine;
          for (int k = 0; k < 4; ++k) js.submit([&] { busy_ns(5'000); inner.fetch_add(1); }, JobPriority::Background, &mine);
          js.wait(mine);
          outer.fetch_add(1);
        }, JobPriority::Normal, &c);
      }
      js.shutdown(mode);
    }
    VI_CHECK(c.done());
    if (mode == JobSystem::ShutdownMode::Drain) {
      VI_CHECK_EQ(outer.load(), 200);
      VI_CHECK_EQ(inner.load(), 800);
    } else {
      VI_CHECK_EQ(static_cast<uint64_t>(outer.load()) + c.cancelled(), uint64_t{200});
      VI_CHECK_EQ(inner.load(), outer.load() * 4);  // a job that ran to completion saw all of its children run
    }
  }
}

VI_TEST(job_queue_full_backpressure) {
  // Tiny queues under load: every job runs exactly once, whether it was queued or ran inline. How many ran inline
  // depends on how fast the workers drain, so that count is not asserted here.
  {
    JobSystemConfig cfg;
    cfg.global_queue_capacity = 4;
    cfg.local_queue_capacity = 2;
    JobSystem js(cfg);
    std::atomic<int> n{0};
    JobCounter c;
    for (int i = 0; i < 20000; ++i) js.submit([&] { n.fetch_add(1); }, static_cast<JobPriority>(i % 3), &c);
    js.wait(c);
    VI_CHECK_EQ(n.load(), 20000);
  }
  // Deterministic back-pressure: one worker per pool, both held by a blocking job, so nothing drains the global
  // queues. Of the jobs submitted from this (non-worker) thread, exactly kCapacity per queue are queued (Critical,
  // Normal and Background each have their own) and every other one runs inline on this thread.
  constexpr size_t kCapacity = 4;
  constexpr int kJobs = 300;
  JobSystemConfig cfg;
  cfg.performance_workers = 1;
  cfg.background_workers = 1;
  cfg.global_queue_capacity = kCapacity;
  cfg.local_queue_capacity = 2;
  JobSystem js(cfg);
  std::atomic<int> started{0}, n{0};
  std::atomic<bool> release{false};
  JobCounter blockers, c;
  auto block = [&] {
    started.fetch_add(1);
    while (!release.load()) std::this_thread::yield();
  };
  js.submit(block, JobPriority::Normal, &blockers);
  js.submit(block, JobPriority::Background, &blockers);
  for (int waits = 0; started.load() < 2 && waits < 10'000; ++waits) Sleep(1);
  const bool both_held = started.load() == 2;
  if (both_held)
    for (int i = 0; i < kJobs; ++i) js.submit([&] { n.fetch_add(1); }, static_cast<JobPriority>(i % 3), &c);
  const uint64_t inline_before_release = js.stats().ran_inline_queue_full;
  release.store(true);
  js.wait(blockers);
  js.wait(c);
  VI_REQUIRE(both_held);
  VI_CHECK_EQ(n.load(), kJobs);
  VI_CHECK_EQ(inline_before_release, uint64_t{kJobs} - 3 * kCapacity);
}

VI_TEST(job_worker_policies_and_spill_rules) {
  const Topology& t = system_topology();
  JobSystem js;
  // Worker thread state observed from inside jobs.
  std::atomic<int> perf_ok{0}, perf_bad{0}, bg_ok{0}, bg_bad{0}, normal_on_bg{0};
  JobCounter c;
  auto perf_sets = js.performance_cpu_sets();
  auto bg_sets = js.background_cpu_sets();
  std::sort(perf_sets.begin(), perf_sets.end());
  std::sort(bg_sets.begin(), bg_sets.end());
  for (int i = 0; i < 400; ++i) {
    js.submit([&] {
      const std::wstring name = get_thread_name();
      if (starts_with(name, L"vi.bg.")) normal_on_bg.fetch_add(1);  // forbidden without AllowEfficiencySpill
      if (!starts_with(name, L"vi.perf.")) return;
      auto s = get_thread_cpu_sets();
      std::sort(s.begin(), s.end());
      const auto q = get_thread_qos();
      (s == perf_sets && (!q || *q == QosLevel::High) ? perf_ok : perf_bad).fetch_add(1);
    }, JobPriority::Normal, &c);
    js.submit([&] {
      if (!starts_with(get_thread_name(), L"vi.bg.")) return;
      auto s = get_thread_cpu_sets();
      std::sort(s.begin(), s.end());
      const auto q = get_thread_qos();
      (s == bg_sets && (!q || *q == QosLevel::Eco) ? bg_ok : bg_bad).fetch_add(1);
    }, JobPriority::Background, &c);
  }
  VI_REQUIRE(wait_without_helping(c));
  VI_CHECK_EQ(perf_ok.load(), 400);  // no helper thread: every Normal job ran on a performance worker
  VI_CHECK_EQ(perf_bad.load(), 0);
  VI_CHECK_EQ(bg_ok.load(), 400);
  VI_CHECK_EQ(bg_bad.load(), 0);
  VI_CHECK_EQ(normal_on_bg.load(), 0);
  // Reserved main core: excluded from the performance workers' selection.
  if (const auto r = js.reserved_main_cpu_set()) {
    VI_CHECK(std::find(perf_sets.begin(), perf_sets.end(), *r) == perf_sets.end());
    VI_CHECK_EQ(perf_sets.size() + 1, t.performance_class().cpu_set_ids.size());
  }
  if (t.is_hybrid()) VI_CHECK(bg_sets == t.efficiency_class().cpu_set_ids);
  VI_CHECK_EQ(js.performance_worker_count(), static_cast<size_t>(std::max<int>(1, static_cast<int>(t.performance_class().logical_processors) - 1)));
}

// The main/caller thread adopts the reserved performance CPU set (excluded from the workers), HighQoS and a name.
// Runs on a fresh thread so the test runner thread's policy is untouched.
VI_TEST(job_adopt_main_thread_policy_uses_reserved_cpu_set) {
  const Topology& t = system_topology();
  JobSystem js;
  bool ok = false;
  std::vector<uint32_t> sets;
  std::wstring name;
  std::optional<QosLevel> qos;
  std::thread th([&] {
    ok = js.adopt_main_thread_policy();
    sets = get_thread_cpu_sets();
    name = get_thread_name();
    qos = get_thread_qos();
  });
  th.join();
  VI_CHECK(ok);
  VI_CHECK(name == L"vi.main");
  if (qos) VI_CHECK(*qos == QosLevel::High);
  if (const auto r = js.reserved_main_cpu_set()) {
    VI_CHECK(sets == std::vector<uint32_t>{*r});
    const auto& pids = t.performance_class().cpu_set_ids;
    VI_CHECK(std::find(pids.begin(), pids.end(), *r) != pids.end());
  } else {
    VI_CHECK(sets.empty());  // no reservation possible (single performance CPU set): selection left unrestricted
  }
}

VI_TEST(job_background_jobs_land_on_efficiency_cores) {
  const Topology& t = system_topology();
  if (!t.is_hybrid()) VI_SKIP("single core class: no efficiency cores to verify");
  JobSystem js;
  const uint8_t eff = t.efficiency_class().efficiency_class;
  // `samples` only counts samples taken while >= 1 efficiency CPU set was available both before and after reading
  // the current processor; samples while the OS had parked / exclusively allocated the WHOLE class are `excluded`
  // (documented OS escape, see available_cpu_sets_of_class). Up to 3 rounds to collect enough eligible samples.
  std::atomic<int> on_eff{0}, samples{0}, excluded{0}, api_errors{0};
  constexpr int kWanted = 2000;
  for (int round = 0; round < 3 && samples.load() < kWanted; ++round) {
    JobCounter c;
    for (int i = 0; i < 2000; ++i) {
      js.submit([&] {
        if (!starts_with(get_thread_name(), L"vi.bg.")) return;  // only worker executions count
        for (int k = 0; k < 4; ++k) {  // sample a few times during the job
          busy_ns(25'000);
          const int before = available_cpu_sets_of_class(eff);
          const bool on = current_efficiency_class() == eff;
          const int after = available_cpu_sets_of_class(eff);
          if (before < 0 || after < 0) {
            api_errors.fetch_add(1);
          } else if (before == 0 || after == 0) {
            excluded.fetch_add(1);
          } else {
            samples.fetch_add(1);
            if (on) on_eff.fetch_add(1);
          }
        }
      }, JobPriority::Background, &c);
    }
    js.wait(c);
  }
  VI_CHECK_EQ(api_errors.load(), 0);
  VI_INFO("background samples on efficiency class: %d / %d eligible (%d excluded: whole class parked/unavailable)",
          on_eff.load(), samples.load(), excluded.load());
  if (samples.load() < 400)
    VI_SKIP("efficiency CPU sets were parked by power management for most of the run (" +
            std::to_string(excluded.load()) + " samples excluded, " + std::to_string(samples.load()) +
            " eligible): placement not verifiable now");
  const double frac = static_cast<double>(on_eff.load()) / samples.load();
  VI_CHECK(frac >= 0.90);  // CPU sets are soft affinity: allow up to 10% elsewhere
}
