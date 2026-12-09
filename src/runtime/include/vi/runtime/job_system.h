#pragma once
// Role-based job system derived from the hybrid CPU topology.
//
// Pools
//   * Performance pool: workers = (logical processors of the performance class) - 1, soft-affinitised (CPU sets) to
//     the performance class with HighQoS. One performance CPU set is reserved for the caller/main thread
//     (reserved_main_cpu_set(), adopt_main_thread_policy()). Serves JobPriority::Critical (drained first) and
//     JobPriority::Normal.
//   * Background pool: one worker per efficiency-class logical processor, soft-affinitised to the efficiency class
//     with EcoQoS. Serves JobPriority::Background. On a non-hybrid machine it shares the single class (1 worker).
//     CPU sets are soft affinity by OS contract: if power management parks EVERY efficiency-class CPU set (observed
//     on the target in Balanced / better-battery mode under load), Windows runs these workers on other processors
//     until a set is unparked. This is intended (it composes with core parking); hard affinity would force unparking.
//   * Normal jobs submitted with JobFlags::AllowEfficiencySpill go to a dedicated spill queue that performance
//     workers drain like normal work and that idle background workers may ALSO take. Without the flag, Normal work
//     never runs on the background pool.
//
// Queues: bounded lock-free Vyukov MPMC rings (mpmc_queue.h): per pool and priority a global queue, plus one local
// queue per worker. Jobs submitted from a worker of the target pool go to its local queue; idle workers steal from
// the local queues of other workers of the SAME pool. When a queue is full the submitting thread runs the job inline
// (back-pressure; never blocks, never drops).
//
// Waiting: wait(counter) never blocks while it can make progress: it executes runnable jobs of the caller's pool
// (a worker helps its own pool; any other thread helps the performance pool), then spins, yields, and finally
// sleeps on the counter address (WaitOnAddress, woken when the counter reaches zero, re-polled every 1 ms so jobs
// spawned meanwhile are still helped with). Once shutdown has begun, wait() helps with jobs of ANY pool, because the
// workers of the other pool may already have exited (guarantees progress for cross-pool waits during shutdown).
//
// Exceptions: an exception escaping a counted job is captured (first one wins) and rethrown by wait() on that
// counter after all its jobs finished; exceptions from uncounted jobs are logged and counted in stats().
//
// Shutdown: Drain (default, also used by the destructor) runs every queued job - including jobs spawned while
// draining - before returning; Cancel discards jobs that have not started (their counters are still released and
// report cancelled()). Exception: a job that is still running and calls wait() keeps helping, so queued jobs it
// picks up meanwhile still run (needed for progress). After shutdown, submit() executes the job synchronously.
// Submitting from non-job threads concurrently with shutdown() is a usage error.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "vi/runtime/topology.h"

namespace vi::runtime {

enum class JobPriority : uint8_t { Critical, Normal, Background };

enum class JobFlags : uint32_t {
  None = 0,
  AllowEfficiencySpill = 1u << 0,  // Normal job may also be executed by the background (efficiency-core) pool
};
constexpr JobFlags operator|(JobFlags a, JobFlags b) { return static_cast<JobFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b)); }
constexpr bool has_flag(JobFlags v, JobFlags bit) { return (static_cast<uint32_t>(v) & static_cast<uint32_t>(bit)) != 0; }

class JobSystem;

// Counts outstanding jobs. Must outlive every job counted on it (wait() on it before destroying it).
class JobCounter {
 public:
  JobCounter() = default;
  JobCounter(const JobCounter&) = delete;
  JobCounter& operator=(const JobCounter&) = delete;

  int64_t pending() const { return pending_.load(std::memory_order_acquire); }
  bool done() const { return pending() == 0; }
  uint64_t cancelled() const { return cancelled_.load(std::memory_order_acquire); }

 private:
  friend class JobSystem;
  void finish_one() noexcept;
  void capture(std::exception_ptr e) noexcept;
  void rethrow_if_failed();

  // Increments are relaxed: the job carrying the matching decrement is published through a queue cell's release
  // store, so the increment happens-before that decrement. Decrements are acq_rel RMWs forming one release
  // sequence; the waiter's acquire load of 0 therefore synchronises with every finished job.
  std::atomic<int64_t> pending_{0};
  std::atomic<bool> failed_{false};
  std::exception_ptr exception_;  // written once (by the CAS winner on failed_) before its finish_one()
  std::atomic<uint64_t> cancelled_{0};
};

namespace detail {

inline constexpr size_t kJobInlineBytes = 40;

// 56 bytes, so a queue cell (8-byte sequence + Job) is exactly one cache line.
struct Job {
  void (*thunk)(void* storage, bool run) = nullptr;  // run=false: destroy without invoking (cancellation)
  JobCounter* counter = nullptr;
  alignas(8) unsigned char storage[kJobInlineBytes]{};
};
static_assert(sizeof(Job) == 56);
static_assert(std::is_trivially_copyable_v<Job>);

// Callables are stored inline only when copying their bytes is a valid copy (trivially copyable): the queues move
// jobs with plain copies. Anything else is heap-allocated and owned through the thunk.
template <class F>
inline constexpr bool kInlineJob = std::is_trivially_copyable_v<F> && sizeof(F) <= kJobInlineBytes && alignof(F) <= 8;

template <class F>
void inline_thunk(void* s, bool run) {
  if (run) (*std::launder(static_cast<F*>(s)))();
}

template <class F>
void heap_thunk(void* s, bool run) {
  F* f;
  std::memcpy(&f, s, sizeof f);
  std::unique_ptr<F> owner(f);  // destroyed even if the call throws
  if (run) (*f)();
}

template <class Fn>
Job make_job(Fn&& fn) {
  using F = std::decay_t<Fn>;
  Job j;
  if constexpr (kInlineJob<F>) {
    ::new (static_cast<void*>(j.storage)) F(std::forward<Fn>(fn));
    j.thunk = &inline_thunk<F>;
  } else {
    F* p = new F(std::forward<Fn>(fn));  // may throw: nothing has been enqueued or counted yet
    std::memcpy(j.storage, &p, sizeof p);
    j.thunk = &heap_thunk<F>;
  }
  return j;
}

}  // namespace detail

struct JobSystemConfig {
  int performance_workers = -1;       // -1: performance-class logical processors - 1 (min 1)
  int background_workers = -1;        // -1: efficiency-class logical processors (min 1)
  bool reserve_main_core = true;      // keep one performance CPU set out of the workers' selection
  bool apply_thread_policies = true;  // CPU sets, QoS, names, priorities on workers
  int performance_priority = 0;       // THREAD_PRIORITY_NORMAL
  int background_priority = 0;        // THREAD_PRIORITY_NORMAL (EcoQoS already de-prioritises placement/frequency)
  size_t global_queue_capacity = size_t{1} << 14;  // per pool & priority (power of two)
  size_t local_queue_capacity = size_t{1} << 10;   // per worker (power of two)
  uint32_t idle_spin = 2048;          // PAUSE iterations before an idle worker sleeps
};

struct JobSystemStats {
  uint64_t executed_performance = 0;   // by performance workers
  uint64_t executed_background = 0;    // by background workers
  uint64_t executed_by_helpers = 0;    // by non-worker threads inside wait()/drain
  uint64_t stolen = 0;
  uint64_t spilled_to_background = 0;  // spill-queue jobs executed by background workers
  uint64_t ran_inline_queue_full = 0;
  uint64_t unhandled_exceptions = 0;   // thrown by jobs without a counter
};

class JobSystem {
 public:
  enum class ShutdownMode : uint8_t { Drain, Cancel };

  explicit JobSystem(const JobSystemConfig& cfg = {});
  JobSystem(const JobSystemConfig& cfg, const Topology& topo);
  ~JobSystem();
  JobSystem(const JobSystem&) = delete;
  JobSystem& operator=(const JobSystem&) = delete;

  template <class F>
  void submit(F&& f, JobPriority p = JobPriority::Normal, JobCounter* counter = nullptr,
              JobFlags flags = JobFlags::None) {
    enqueue(detail::make_job(std::forward<F>(f)), counter, p, flags);
  }

  // Waits until `counter` reaches zero, executing runnable jobs meanwhile. Rethrows the first job exception.
  void wait(JobCounter& counter);

  // Calls fn(chunk_begin, chunk_end) for consecutive chunks of at most `grain` indices covering [begin, end) and
  // waits for all of them (helping). Exceptions from fn propagate after every chunk has finished.
  template <class F>
  void parallel_for(size_t begin, size_t end, size_t grain, F&& fn, JobPriority p = JobPriority::Normal,
                    JobFlags flags = JobFlags::None) {
    if (end <= begin) return;
    if (grain == 0) grain = 1;
    auto* f = &fn;  // lives on this frame until wait() returns
    JobCounter counter;
    for (size_t b = begin; b < end;) {
      const size_t e = (end - b > grain) ? b + grain : end;
      auto chunk = [f, b, e] { (*f)(b, e); };
      static_assert(detail::kInlineJob<decltype(chunk)>, "chunk jobs must not allocate");
      submit(chunk, p, &counter, flags);
      b = e;
    }
    wait(counter);
  }

  void shutdown(ShutdownMode mode = ShutdownMode::Drain);
  bool running() const;

  size_t performance_worker_count() const;
  size_t background_worker_count() const;
  const std::vector<uint32_t>& performance_cpu_sets() const;  // worker selection (excludes the reserved set)
  const std::vector<uint32_t>& background_cpu_sets() const;
  std::optional<uint32_t> reserved_main_cpu_set() const;
  // Applies name "vi.main", HighQoS and (if any) the reserved performance CPU set to the calling thread.
  bool adopt_main_thread_policy() const;
  bool on_worker_thread() const;
  JobSystemStats stats() const;

 private:
  void enqueue(detail::Job j, JobCounter* c, JobPriority p, JobFlags f) noexcept;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace vi::runtime
