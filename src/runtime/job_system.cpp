#include "vi/runtime/job_system.h"

#include <windows.h>
#include <immintrin.h>

#include <algorithm>
#include <stdexcept>
#include <string>
#include <thread>

#include "vi/core/log.h"
#include "vi/runtime/mpmc_queue.h"
#include "vi/runtime/thread_policy.h"

#if defined(_MSC_VER)
#pragma warning(disable : 4324)  // structure padded due to alignment specifier (intentional cache-line isolation)
#endif

namespace vi::runtime {

using detail::Job;

// ---- JobCounter --------------------------------------------------------------------------------------------------

void JobCounter::finish_one() noexcept {
  if (pending_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    // WakeByAddressAll only uses the address as a key (it never dereferences it), so it is harmless even if the
    // waiter has already observed 0 and destroyed the counter; at worst another waiter gets a spurious wake-up.
    WakeByAddressAll(&pending_);
  }
}

void JobCounter::capture(std::exception_ptr e) noexcept {
  bool expected = false;
  if (failed_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) exception_ = std::move(e);
}

void JobCounter::rethrow_if_failed() {
  if (failed_.load(std::memory_order_acquire)) {
    std::exception_ptr e = std::move(exception_);
    exception_ = nullptr;
    failed_.store(false, std::memory_order_relaxed);
    if (e) std::rethrow_exception(e);
  }
}

// ---- implementation ----------------------------------------------------------------------------------------------

struct JobSystem::Impl {
  enum State : int { Running = 0, Draining, Cancelling, Stopped };
  enum class Kind : uint8_t { Performance, Background };

  struct Pool;
  struct Worker {
    Worker(Impl* i, Pool* p, uint32_t idx, size_t local_cap) : impl(i), pool(p), index(idx), local(local_cap) {
      rng = 0x9E3779B9u * (idx + 1) + (p->kind == Kind::Background ? 0x5bd1e995u : 0u);
    }
    Impl* impl;
    Pool* pool;
    uint32_t index;
    MpmcQueue<Job> local;
    std::thread thread;
    uint32_t rng;
    std::atomic<uint64_t> executed{0};
    std::atomic<uint64_t> stolen{0};
    std::atomic<uint64_t> spilled{0};
  };

  struct Pool {
    Pool(Kind k, size_t cap) : kind(k), primary(cap) {}
    Kind kind;
    MpmcQueue<Job> primary;                    // Normal (performance) / Background (background)
    std::unique_ptr<MpmcQueue<Job>> critical;  // performance only
    std::unique_ptr<MpmcQueue<Job>> spill;     // performance only: Normal + AllowEfficiencySpill
    std::vector<std::unique_ptr<Worker>> workers;
    std::vector<uint32_t> cpu_sets;
    QosLevel qos = QosLevel::Default;
    int priority = 0;
    // Sleep/wake protocol (see worker_main): `epoch` is bumped after every publish; idle workers register in
    // `sleepers`, re-check the queues and then WaitOnAddress(epoch, observed). All seq_cst so that either the
    // submitter sees the sleeper (and wakes it) or the sleeper's re-check sees the job / a changed epoch.
    alignas(kCacheLine) std::atomic<uint32_t> epoch{0};
    alignas(kCacheLine) std::atomic<uint32_t> sleepers{0};
  };

  JobSystemConfig cfg;
  Pool perf;
  Pool bg;
  std::optional<uint32_t> reserved;
  alignas(kCacheLine) std::atomic<int> state{Running};
  std::atomic<uint64_t> helper_executed{0};
  std::atomic<uint64_t> inline_full{0};
  std::atomic<uint64_t> unhandled{0};

  Impl(const JobSystemConfig& c, const Topology& topo)
      : cfg(c), perf(Kind::Performance, c.global_queue_capacity), bg(Kind::Background, c.global_queue_capacity) {
    perf.critical = std::make_unique<MpmcQueue<Job>>(c.global_queue_capacity);
    perf.spill = std::make_unique<MpmcQueue<Job>>(c.global_queue_capacity);

    const CoreClass& pc = topo.performance_class();
    const CoreClass& ec = topo.efficiency_class();
    perf.cpu_sets = pc.cpu_set_ids;
    if (c.reserve_main_core && perf.cpu_sets.size() >= 2) {
      // Reserve the LAST performance CPU set for the main thread: low-numbered processors tend to absorb more
      // interrupt/DPC work on Windows, which hurts a latency-critical main thread more than a worker.
      reserved = perf.cpu_sets.back();
      perf.cpu_sets.pop_back();
    }
    bg.cpu_sets = topo.is_hybrid() ? ec.cpu_set_ids : pc.cpu_set_ids;
    perf.qos = QosLevel::High;
    bg.qos = QosLevel::Eco;
    perf.priority = c.performance_priority;
    bg.priority = c.background_priority;

    const int auto_perf = std::max<int>(1, static_cast<int>(pc.logical_processors) - 1);
    const int auto_bg = topo.is_hybrid() ? std::max<int>(1, static_cast<int>(ec.logical_processors)) : 1;
    const int n_perf = c.performance_workers >= 1 ? c.performance_workers : auto_perf;
    const int n_bg = c.background_workers >= 1 ? c.background_workers : auto_bg;
    for (int i = 0; i < n_perf; ++i)
      perf.workers.push_back(std::make_unique<Worker>(this, &perf, static_cast<uint32_t>(i), c.local_queue_capacity));
    for (int i = 0; i < n_bg; ++i)
      bg.workers.push_back(std::make_unique<Worker>(this, &bg, static_cast<uint32_t>(i), c.local_queue_capacity));
  }

  void start() {
    // Every Worker object exists before any thread starts: workers steal from each other's local queues.
    try {
      for (auto* pool : {&perf, &bg})
        for (auto& w : pool->workers) w->thread = std::thread([this, wp = w.get()] { worker_main(*wp); });
    } catch (...) {
      state.store(Cancelling, std::memory_order_seq_cst);
      wake_all(perf);
      wake_all(bg);
      join_all();
      throw;
    }
  }

  void join_all() {
    for (auto* pool : {&perf, &bg})
      for (auto& w : pool->workers)
        if (w->thread.joinable()) w->thread.join();
  }

  static void wake_one(Pool& p) {
    p.epoch.fetch_add(1, std::memory_order_seq_cst);
    if (p.sleepers.load(std::memory_order_seq_cst) != 0) WakeByAddressSingle(&p.epoch);
  }
  static void wake_all(Pool& p) {
    p.epoch.fetch_add(1, std::memory_order_seq_cst);
    WakeByAddressAll(&p.epoch);
  }

  // `stat` (if any) is bumped BEFORE the counter is released, so a waiter that observes the counter at zero also
  // observes the statistic (relaxed increment sequenced before the acq_rel decrement it synchronises with).
  void execute(Job& j, std::atomic<uint64_t>* stat = nullptr) noexcept {
    try {
      j.thunk(j.storage, true);
    } catch (...) {
      if (j.counter) {
        j.counter->capture(std::current_exception());
      } else {
        unhandled.fetch_add(1, std::memory_order_relaxed);
        VI_ERROR("job system: exception escaped an uncounted job (ignored)");
      }
    }
    if (stat) stat->fetch_add(1, std::memory_order_relaxed);
    if (j.counter) j.counter->finish_one();
  }

  void discard(Job& j) noexcept {
    j.thunk(j.storage, false);  // destroys the callable (heap thunks); inline callables are trivially destructible
    if (j.counter) {
      j.counter->cancelled_.fetch_add(1, std::memory_order_relaxed);
      j.counter->finish_one();
    }
  }

  static uint32_t next_rand(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
  }

  bool steal(Pool& p, Worker* self, uint32_t& rng, Job& out) {
    const size_t n = p.workers.size();
    if (n == 0) return false;
    const size_t start = next_rand(rng) % n;
    for (size_t k = 0; k < n; ++k) {
      Worker* v = p.workers[(start + k) % n].get();
      if (v == self) continue;
      if (v->local.try_pop(out)) {
        if (self) self->stolen.fetch_add(1, std::memory_order_relaxed);
        return true;
      }
    }
    return false;
  }

  // Job selection order. Performance: critical > own local > normal > spill > steal.
  // Background: own local > background > steal > spill (normal work explicitly allowed onto efficiency cores).
  bool find_job(Worker* self, Job& out) {
    if (self && self->pool == &bg) {
      if (self->local.try_pop(out) || bg.primary.try_pop(out) || steal(bg, self, self->rng, out)) return true;
      if (perf.spill->try_pop(out)) {
        self->spilled.fetch_add(1, std::memory_order_relaxed);
        return true;
      }
      return false;
    }
    if (perf.critical->try_pop(out)) return true;
    if (self && self->local.try_pop(out)) return true;
    if (perf.primary.try_pop(out) || perf.spill->try_pop(out)) return true;
    thread_local uint32_t helper_rng = (0x2545F491u ^ GetCurrentThreadId()) | 1u;
    return steal(perf, self, self ? self->rng : helper_rng, out);
  }

  // Any queued job of either pool. Used by wait() once shutdown has begun: workers of the other pool may already
  // have exited, so a job waiting on cross-pool work must be able to run it itself to guarantee progress.
  bool find_any(Job& out) {
    if (perf.critical->try_pop(out) || perf.primary.try_pop(out) || perf.spill->try_pop(out) || bg.primary.try_pop(out))
      return true;
    for (auto* pool : {&perf, &bg})
      for (auto& w : pool->workers)
        if (w->local.try_pop(out)) return true;
    return false;
  }

  bool pool_has_visible_work(const Pool& p) const {
    if (!p.primary.approx_empty()) return true;
    if (p.critical && !p.critical->approx_empty()) return true;
    if (p.spill && !p.spill->approx_empty()) return true;
    for (const auto& w : p.workers)
      if (!w->local.approx_empty()) return true;
    return false;
  }

  void worker_main(Worker& w);
  void enqueue(Job j, JobCounter* c, JobPriority p, JobFlags f) noexcept;
  void drain_residual(bool run) noexcept;
};

namespace {
struct TlsWorker {
  const void* impl = nullptr;  // JobSystem::Impl (private type, compared by address only)
  void* worker = nullptr;
};
thread_local TlsWorker tls_worker;
}  // namespace

void JobSystem::Impl::worker_main(Worker& w) {
  tls_worker = {this, &w};
  Pool& p = *w.pool;
  if (cfg.apply_thread_policies) {
    ThreadPolicy tp;
    tp.name = std::wstring(p.kind == Kind::Performance ? L"vi.perf." : L"vi.bg.") + std::to_wstring(w.index);
    tp.cpu_set_ids = p.cpu_sets;
    tp.qos = p.qos;
    tp.priority = p.priority;
    const PolicyResult r = apply_thread_policy(tp);
    if (!r.ok)
      VI_WARN("job worker %ls: policy partially applied (cpu_sets=%u qos=%u prio=%u name=0x%lx)", tp.name.c_str(),
              r.cpu_sets_error, r.qos_error, r.priority_error, static_cast<unsigned long>(r.name_hresult));
  }
  uint32_t idle = 0;
  const uint32_t spin_limit = p.kind == Kind::Background ? std::max<uint32_t>(cfg.idle_spin / 4, 1) : cfg.idle_spin;
  for (;;) {
    // Cancel must win over pending work: check before taking another job (at most the current job finishes).
    if (state.load(std::memory_order_acquire) == Cancelling) break;
    Job j;
    if (find_job(&w, j)) {
      execute(j, &w.executed);
      idle = 0;
      continue;
    }
    const int st = state.load(std::memory_order_seq_cst);
    if (st == Cancelling) break;
    if (st == Draining) {
      // Leave once nothing is visible; jobs published after this point are run by shutdown()'s residual drain.
      if (!pool_has_visible_work(p) && !(p.kind == Kind::Background && !perf.spill->approx_empty())) break;
      _mm_pause();
      continue;
    }
    if (++idle < spin_limit) {
      _mm_pause();
      continue;
    }
    // Sleep protocol: register, snapshot epoch, re-check, then sleep only if the epoch is still unchanged.
    p.sleepers.fetch_add(1, std::memory_order_seq_cst);
    const uint32_t seen = p.epoch.load(std::memory_order_seq_cst);
    if (find_job(&w, j)) {
      p.sleepers.fetch_sub(1, std::memory_order_seq_cst);
      execute(j, &w.executed);
      idle = 0;
      continue;
    }
    if (state.load(std::memory_order_seq_cst) == Running) {
      uint32_t cmp = seen;
      WaitOnAddress(&p.epoch, &cmp, sizeof cmp, INFINITE);
    }
    p.sleepers.fetch_sub(1, std::memory_order_seq_cst);
    idle = 0;
  }
  tls_worker = {};
}

void JobSystem::Impl::enqueue(Job j, JobCounter* c, JobPriority prio, JobFlags f) noexcept {
  j.counter = c;
  if (c) c->pending_.fetch_add(1, std::memory_order_relaxed);
  if (state.load(std::memory_order_acquire) == Stopped) {
    execute(j);  // after shutdown: synchronous
    return;
  }
  Worker* self = (tls_worker.impl == this) ? static_cast<Worker*>(tls_worker.worker) : nullptr;
  const bool spill = prio == JobPriority::Normal && has_flag(f, JobFlags::AllowEfficiencySpill);
  Pool& pool = prio == JobPriority::Background ? bg : perf;
  MpmcQueue<Job>* global = prio == JobPriority::Critical ? perf.critical.get()
                           : spill                       ? perf.spill.get()
                                                         : &pool.primary;
  // Work spawned by a worker of the target pool stays local (cache-warm, no global contention) unless it is
  // Critical (must be visible to every performance worker first) or spillable (must be reachable by both pools).
  const bool use_local = self && self->pool == &pool && prio != JobPriority::Critical && !spill;
  const bool pushed = (use_local && self->local.try_push(j)) || global->try_push(j);
  if (!pushed) {
    // Bounded queues are full: apply back-pressure by running the job on the submitting thread.
    execute(j, &inline_full);
    return;
  }
  wake_one(pool);
  // Spillable work only wakes the efficiency pool when no performance worker is asleep (all busy).
  if (spill && perf.sleepers.load(std::memory_order_seq_cst) == 0) wake_one(bg);
}

void JobSystem::Impl::drain_residual(bool run) noexcept {
  std::vector<MpmcQueue<Job>*> qs = {perf.critical.get(), &perf.primary, perf.spill.get(), &bg.primary};
  for (auto* pool : {&perf, &bg})
    for (auto& w : pool->workers) qs.push_back(&w->local);
  for (bool any = true; any;) {
    any = false;
    for (auto* q : qs) {
      Job j;
      while (q->try_pop(j)) {
        any = true;
        if (run) {
          execute(j, &helper_executed);
        } else {
          discard(j);
        }
      }
    }
  }
}

// ---- public API --------------------------------------------------------------------------------------------------

JobSystem::JobSystem(const JobSystemConfig& cfg) : JobSystem(cfg, system_topology()) {}

JobSystem::JobSystem(const JobSystemConfig& cfg, const Topology& topo) : impl_(std::make_unique<Impl>(cfg, topo)) {
  impl_->start();
  VI_DEBUG("job system: %zu performance workers, %zu background workers", impl_->perf.workers.size(),
           impl_->bg.workers.size());
}

JobSystem::~JobSystem() {
  if (impl_ && impl_->state.load() != Impl::Stopped) shutdown(ShutdownMode::Drain);
}

void JobSystem::enqueue(Job j, JobCounter* c, JobPriority p, JobFlags f) noexcept { impl_->enqueue(j, c, p, f); }

void JobSystem::wait(JobCounter& c) {
  Impl& im = *impl_;
  auto* self = (tls_worker.impl == &im) ? static_cast<Impl::Worker*>(tls_worker.worker) : nullptr;
  uint32_t idle = 0;
  for (;;) {
    int64_t v = c.pending_.load(std::memory_order_acquire);
    if (v <= 0) break;
    Job j;
    const bool shutting_down = im.state.load(std::memory_order_acquire) != Impl::Running;
    if (im.find_job(self, j) || (shutting_down && im.find_any(j))) {
      im.execute(j, self ? &self->executed : &im.helper_executed);
      idle = 0;
      continue;
    }
    ++idle;
    if (idle < 256) {
      _mm_pause();
    } else if (idle < 320) {
      SwitchToThread();
    } else {
      // Woken immediately when the counter hits zero; the 1 ms timeout bounds how long newly spawned helpable
      // work can sit unnoticed (deadlock freedom when every worker of a pool is waiting).
      WaitOnAddress(&c.pending_, &v, sizeof v, 1);
    }
  }
  c.rethrow_if_failed();
}

void JobSystem::shutdown(ShutdownMode mode) {
  Impl& im = *impl_;
  if (tls_worker.impl == &im) throw std::logic_error("JobSystem::shutdown() called from one of its own workers");
  int expected = Impl::Running;
  const int target = mode == ShutdownMode::Drain ? Impl::Draining : Impl::Cancelling;
  if (!im.state.compare_exchange_strong(expected, target, std::memory_order_seq_cst)) {
    // Already shutting down / stopped: wait for the other caller (or nothing to do).
    while (im.state.load(std::memory_order_acquire) != Impl::Stopped) std::this_thread::yield();
    return;
  }
  Impl::wake_all(im.perf);
  Impl::wake_all(im.bg);
  im.join_all();
  // Workers are gone: run (Drain) or discard (Cancel) whatever is still queued, including jobs spawned by drained
  // jobs, until every queue is empty.
  im.drain_residual(mode == ShutdownMode::Drain);
  im.state.store(Impl::Stopped, std::memory_order_seq_cst);
  im.drain_residual(mode == ShutdownMode::Drain);
}

bool JobSystem::running() const { return impl_->state.load(std::memory_order_acquire) == Impl::Running; }
size_t JobSystem::performance_worker_count() const { return impl_->perf.workers.size(); }
size_t JobSystem::background_worker_count() const { return impl_->bg.workers.size(); }
const std::vector<uint32_t>& JobSystem::performance_cpu_sets() const { return impl_->perf.cpu_sets; }
const std::vector<uint32_t>& JobSystem::background_cpu_sets() const { return impl_->bg.cpu_sets; }
std::optional<uint32_t> JobSystem::reserved_main_cpu_set() const { return impl_->reserved; }
bool JobSystem::on_worker_thread() const { return tls_worker.impl == impl_.get(); }

bool JobSystem::adopt_main_thread_policy() const {
  ThreadPolicy tp;
  tp.name = L"vi.main";
  tp.qos = QosLevel::High;
  if (impl_->reserved) tp.cpu_set_ids = {*impl_->reserved};
  return apply_thread_policy(tp).ok;
}

JobSystemStats JobSystem::stats() const {
  JobSystemStats s;
  for (auto& w : impl_->perf.workers) {
    s.executed_performance += w->executed.load(std::memory_order_relaxed);
    s.stolen += w->stolen.load(std::memory_order_relaxed);
  }
  for (auto& w : impl_->bg.workers) {
    s.executed_background += w->executed.load(std::memory_order_relaxed);
    s.stolen += w->stolen.load(std::memory_order_relaxed);
    s.spilled_to_background += w->spilled.load(std::memory_order_relaxed);
  }
  s.executed_by_helpers = impl_->helper_executed.load(std::memory_order_relaxed);
  s.ran_inline_queue_full = impl_->inline_full.load(std::memory_order_relaxed);
  s.unhandled_exceptions = impl_->unhandled.load(std::memory_order_relaxed);
  return s;
}

}  // namespace vi::runtime
