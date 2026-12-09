#include "vi/runtime/cpu_bench.h"

#include <windows.h>
#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <utility>

#include "vi/core/log.h"
#include "vi/core/timer.h"
#include "vi/runtime/thread_policy.h"

#if defined(_MSC_VER)
#pragma warning(disable : 4324)  // structure padded due to alignment specifier (intentional cache-line isolation)
#endif

namespace vi::runtime {
namespace {

constexpr size_t kLine = 64;

double median(std::vector<double> v) {
  if (v.empty()) return 0.0;
  std::sort(v.begin(), v.end());
  const size_t n = v.size();
  return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

struct Budget {
  int64_t deadline;
  explicit Budget(double seconds) : deadline(qpc_now() + static_cast<int64_t>(seconds * static_cast<double>(qpc_frequency()))) {}
  bool expired() const { return qpc_now() >= deadline; }
  // True if at least `seconds` remain. Expensive steps (chain construction, buffer first-touch) are only started
  // when their conservative estimate fits, so the whole run stays inside the budget rather than overrunning it.
  bool allows(double seconds) const {
    return static_cast<double>(deadline - qpc_now()) / static_cast<double>(qpc_frequency()) >= seconds;
  }
};

// Conservative worst-case cost estimates (seconds) on a loaded machine.
double latency_step_estimate_s(size_t bytes, size_t classes, const CpuBenchConfig& cfg) {
  const double build = static_cast<double>(bytes / kLine) * 500e-9;  // shuffle + random pointer stores + page faults
  const double per_class = 0.1 + cfg.samples * cfg.latency_sample_ms * 1e-3 + static_cast<double>(std::min<size_t>(bytes / kLine, 1u << 18)) * 400e-9;
  return build + static_cast<double>(classes) * per_class;
}
double bandwidth_config_estimate_s(size_t bytes, const CpuBenchConfig& cfg) {
  // read + write + copy(2x bytes) per pass at a pessimistic 4 GB/s.
  return 0.1 + cfg.samples * cfg.bandwidth_passes * 4.0 * static_cast<double>(bytes) / 4e9;
}

// RAII committed buffer (page aligned, zero filled).
struct VBuf {
  void* p = nullptr;
  size_t n = 0;
  explicit VBuf(size_t bytes) : n(bytes) { p = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
  ~VBuf() {
    if (p) VirtualFree(p, 0, MEM_RELEASE);
  }
  VBuf(const VBuf&) = delete;
  VBuf& operator=(const VBuf&) = delete;
  uint8_t* bytes() const { return static_cast<uint8_t*>(p); }
};

uint64_t xorshift64(uint64_t& s) {
  s ^= s << 13;
  s ^= s >> 7;
  s ^= s << 17;
  return s;
}

// Measurement threads: HighQoS (never EcoQoS-throttled) and THREAD_PRIORITY_HIGHEST so that, on a busy machine, a
// pinned thread is not time-sliced behind normal-priority work for whole quanta (fatal for ping-pong). Bounded by
// the benchmark's time budget.
void prepare_bench_thread() {
  set_thread_qos(QosLevel::High);
  set_thread_priority(THREAD_PRIORITY_HIGHEST);
}

// Runs fn(pinned) on a fresh thread hard-pinned to `cs`.
template <class F>
void run_pinned(const CpuSet& cs, F&& fn) {
  std::thread t([&] {
    ScopedPin pin(cs);
    prepare_bench_thread();
    fn(pin.pinned());
  });
  t.join();
}

// ---- pointer chase -------------------------------------------------------------------------------------------------

// Builds one random cycle over all 64-byte lines of the buffer (Sattolo's algorithm yields a single n-cycle, so the
// chase visits every line before repeating and hardware prefetchers cannot predict the next address).
bool build_chain(VBuf& buf, uint64_t seed) {
  const size_t n = buf.n / kLine;
  if (!buf.p || n < 2) return false;
  std::vector<uint32_t> next(n);
  for (size_t i = 0; i < n; ++i) next[i] = static_cast<uint32_t>(i);
  uint64_t s = seed | 1;
  for (size_t i = n - 1; i > 0; --i) {
    const size_t j = static_cast<size_t>(xorshift64(s) % i);  // j in [0, i): Sattolo, not Fisher-Yates
    std::swap(next[i], next[j]);
  }
  uint8_t* base = buf.bytes();
  for (size_t i = 0; i < n; ++i) {
    void* target = base + static_cast<size_t>(next[i]) * kLine;
    std::memcpy(base + i * kLine, &target, sizeof target);
  }
  return true;
}

__declspec(noinline) void* chase(void* p, uint64_t steps) {
  for (uint64_t i = 0; i < steps; i += 8) {
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
    p = *static_cast<void**>(p);
  }
  return p;
}

volatile uintptr_t g_sink = 0;

double measure_latency(void* start, size_t lines, const CpuBenchConfig& cfg, const Budget& budget) {
  void* p = start;
  // Warm: one pass over the chain (bounded so 256 MiB chains do not spend seconds warming DRAM-resident data).
  p = chase(p, (std::min<uint64_t>(lines, 1u << 18) + 7) & ~uint64_t{7});
  // Calibrate the load count for the target sample duration.
  const uint64_t probe = 16384;
  Stopwatch sw;
  p = chase(p, probe);
  const double per_load = std::max(sw.elapsed_ns() / static_cast<double>(probe), 0.05);
  uint64_t steps = static_cast<uint64_t>(cfg.latency_sample_ms * 1e6 / per_load);
  steps = std::clamp<uint64_t>(steps, 8192, uint64_t{64} << 20) & ~uint64_t{7};
  std::vector<double> samples;
  for (int s = 0; s < cfg.samples && !budget.expired(); ++s) {
    Stopwatch t;
    p = chase(p, steps);
    samples.push_back(t.elapsed_ns() / static_cast<double>(steps));
  }
  g_sink = reinterpret_cast<uintptr_t>(p);
  return median(samples);
}

// ---- JIT dependent add chain ---------------------------------------------------------------------------------------

// uint64_t fn(uint64_t iterations /* rcx */):
//   xor eax, eax            31 C0
//   mov r8d, 1              41 B8 01 00 00 00
//   (NOP padding so the loop starts on a 64-byte boundary)
// loop:
//   add rax, r8   x64       4C 01 C0   (REX.W+R, ADD r/m64, r64; ModRM 11 000 000) -> one 64-add dependency chain
//   dec rcx                 48 FF C9   (REX.W, FF /1)
//   jnz loop                0F 85 rel32
//   ret                     C3
// The chain is serial through rax (1-cycle ADD latency), dec/jnz run on other ports in parallel.
class AddChainJit {
 public:
  AddChainJit() {
    uint8_t code[512];
    size_t n = 0;
    auto emit = [&](std::initializer_list<uint8_t> b) {
      for (uint8_t x : b) code[n++] = x;
    };
    emit({0x31, 0xC0});
    emit({0x41, 0xB8, 0x01, 0x00, 0x00, 0x00});
    while (n < 64) code[n++] = 0x90;
    const size_t loop = n;
    for (int i = 0; i < kAddsPerIter; ++i) emit({0x4C, 0x01, 0xC0});
    emit({0x48, 0xFF, 0xC9});
    const int32_t rel = static_cast<int32_t>(static_cast<int64_t>(loop) - static_cast<int64_t>(n + 6));
    emit({0x0F, 0x85});
    std::memcpy(code + n, &rel, 4);
    n += 4;
    emit({0xC3});
    mem_ = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem_) return;
    std::memcpy(mem_, code, n);
    DWORD old = 0;
    if (!VirtualProtect(mem_, 4096, PAGE_EXECUTE_READ, &old)) {  // W^X: never writable and executable at once
      VirtualFree(mem_, 0, MEM_RELEASE);
      mem_ = nullptr;
      return;
    }
    FlushInstructionCache(GetCurrentProcess(), mem_, 4096);
  }
  ~AddChainJit() {
    if (mem_) VirtualFree(mem_, 0, MEM_RELEASE);
  }
  AddChainJit(const AddChainJit&) = delete;
  AddChainJit& operator=(const AddChainJit&) = delete;
  bool ok() const { return mem_ != nullptr; }
  uint64_t operator()(uint64_t iters) const {
    using Fn = uint64_t (*)(uint64_t);
    return reinterpret_cast<Fn>(mem_)(iters);
  }
  static constexpr int kAddsPerIter = 64;

 private:
  void* mem_ = nullptr;
};

// ---- FMA throughput ------------------------------------------------------------------------------------------------

constexpr int kFmaAccumulators = 12;

__declspec(noinline) float fma_kernel(uint64_t iters) {
  // x = x * m + a converges to a / (1 - m) = 1: values stay normal (no denormal or overflow slow paths).
  const __m256 m = _mm256_set1_ps(0.9999999f);
  const __m256 a = _mm256_set1_ps(1e-7f);
  __m256 x0 = _mm256_set1_ps(0.10f), x1 = _mm256_set1_ps(0.11f), x2 = _mm256_set1_ps(0.12f);
  __m256 x3 = _mm256_set1_ps(0.13f), x4 = _mm256_set1_ps(0.14f), x5 = _mm256_set1_ps(0.15f);
  __m256 x6 = _mm256_set1_ps(0.16f), x7 = _mm256_set1_ps(0.17f), x8 = _mm256_set1_ps(0.18f);
  __m256 x9 = _mm256_set1_ps(0.19f), x10 = _mm256_set1_ps(0.20f), x11 = _mm256_set1_ps(0.21f);
  for (uint64_t i = 0; i < iters; ++i) {
    x0 = _mm256_fmadd_ps(x0, m, a);
    x1 = _mm256_fmadd_ps(x1, m, a);
    x2 = _mm256_fmadd_ps(x2, m, a);
    x3 = _mm256_fmadd_ps(x3, m, a);
    x4 = _mm256_fmadd_ps(x4, m, a);
    x5 = _mm256_fmadd_ps(x5, m, a);
    x6 = _mm256_fmadd_ps(x6, m, a);
    x7 = _mm256_fmadd_ps(x7, m, a);
    x8 = _mm256_fmadd_ps(x8, m, a);
    x9 = _mm256_fmadd_ps(x9, m, a);
    x10 = _mm256_fmadd_ps(x10, m, a);
    x11 = _mm256_fmadd_ps(x11, m, a);
  }
  __m256 s = _mm256_add_ps(_mm256_add_ps(_mm256_add_ps(x0, x1), _mm256_add_ps(x2, x3)),
                           _mm256_add_ps(_mm256_add_ps(x4, x5), _mm256_add_ps(x6, x7)));
  s = _mm256_add_ps(s, _mm256_add_ps(_mm256_add_ps(x8, x9), _mm256_add_ps(x10, x11)));
  alignas(32) float out[8];
  _mm256_store_ps(out, s);
  float r = 0;
  for (float f : out) r += f;
  return r;
}

volatile float g_fsink = 0;

template <class Kernel>
double measure_rate(Kernel&& k, double ops_per_iter, double sample_ms, int samples, const Budget& budget) {
  // Returns operations per nanosecond (median).
  uint64_t iters = 4096;
  k(iters);  // warm-up / frequency ramp
  Stopwatch sw;
  k(iters);
  const double ns_per_iter = std::max(sw.elapsed_ns() / static_cast<double>(iters), 0.01);
  iters = std::clamp<uint64_t>(static_cast<uint64_t>(sample_ms * 1e6 / ns_per_iter), 4096, uint64_t{1} << 32);
  std::vector<double> v;
  for (int s = 0; s < samples && !budget.expired(); ++s) {
    Stopwatch t;
    k(iters);
    v.push_back(ops_per_iter * static_cast<double>(iters) / t.elapsed_ns());
  }
  return median(v);
}

// ---- pinned thread team (bandwidth, ping-pong) ---------------------------------------------------------------------

class PinnedTeam {
 public:
  explicit PinnedTeam(std::vector<const CpuSet*> cpus) : n_(cpus.size()), start_(n_), end_(n_), pinned_(n_) {
    for (size_t i = 0; i < n_; ++i) threads_.emplace_back([this, i, cs = cpus[i]] { thread_main(i, *cs); });
    // Wait until every thread has pinned itself (gen 0 handshake).
    while (ready_.load(std::memory_order_acquire) < n_) std::this_thread::yield();
  }
  ~PinnedTeam() {
    quit_.store(true, std::memory_order_release);
    gen_.fetch_add(1, std::memory_order_acq_rel);
    WakeByAddressAll(&gen_);
    for (auto& t : threads_) t.join();
  }
  PinnedTeam(const PinnedTeam&) = delete;
  PinnedTeam& operator=(const PinnedTeam&) = delete;

  bool all_pinned() const {
    return std::all_of(pinned_.begin(), pinned_.end(), [](const std::atomic<bool>& p) { return p.load(); });
  }

  // Runs task(i) on every thread at once (start barrier) and returns max(end) - min(start) in nanoseconds.
  double run(const std::function<void(size_t)>& task) {
    task_ = &task;
    arrived_.store(0, std::memory_order_relaxed);
    finished_.store(0, std::memory_order_relaxed);
    gen_.fetch_add(1, std::memory_order_acq_rel);
    WakeByAddressAll(&gen_);
    for (;;) {
      uint32_t f = finished_.load(std::memory_order_acquire);
      if (f >= n_) break;
      WaitOnAddress(&finished_, &f, sizeof f, 10);
    }
    int64_t s = INT64_MAX, e = INT64_MIN;
    for (size_t i = 0; i < n_; ++i) {
      s = std::min(s, start_[i]);
      e = std::max(e, end_[i]);
    }
    return qpc_to_ns(e - s);
  }
  int64_t start(size_t i) const { return start_[i]; }
  int64_t end(size_t i) const { return end_[i]; }

 private:
  void thread_main(size_t i, const CpuSet& cs) {
    ScopedPin pin(cs);
    prepare_bench_thread();
    pinned_[i].store(pin.pinned());
    uint32_t seen = 0;
    ready_.fetch_add(1, std::memory_order_acq_rel);
    for (;;) {
      uint32_t g;
      while ((g = gen_.load(std::memory_order_acquire)) == seen) WaitOnAddress(&gen_, &seen, sizeof seen, INFINITE);
      seen = g;
      if (quit_.load(std::memory_order_acquire)) break;
      // Start barrier so every thread begins its work at (nearly) the same instant.
      arrived_.fetch_add(1, std::memory_order_acq_rel);
      while (arrived_.load(std::memory_order_acquire) < n_) _mm_pause();
      start_[i] = qpc_now();
      (*task_)(i);
      end_[i] = qpc_now();
      if (finished_.fetch_add(1, std::memory_order_acq_rel) + 1 == n_) WakeByAddressAll(&finished_);
    }
  }

  size_t n_;
  std::vector<int64_t> start_, end_;
  std::vector<std::atomic<bool>> pinned_;
  std::vector<std::thread> threads_;
  const std::function<void(size_t)>* task_ = nullptr;
  alignas(64) std::atomic<uint32_t> gen_{0};
  alignas(64) std::atomic<uint32_t> arrived_{0};
  alignas(64) std::atomic<uint32_t> finished_{0};
  std::atomic<size_t> ready_{0};
  std::atomic<bool> quit_{false};
};

uint64_t read_kernel(const uint8_t* p, size_t bytes) {
  __m256i a0 = _mm256_setzero_si256(), a1 = a0, a2 = a0, a3 = a0;
  for (size_t off = 0; off + 128 <= bytes; off += 128) {
    a0 = _mm256_add_epi64(a0, _mm256_load_si256(reinterpret_cast<const __m256i*>(p + off)));
    a1 = _mm256_add_epi64(a1, _mm256_load_si256(reinterpret_cast<const __m256i*>(p + off + 32)));
    a2 = _mm256_add_epi64(a2, _mm256_load_si256(reinterpret_cast<const __m256i*>(p + off + 64)));
    a3 = _mm256_add_epi64(a3, _mm256_load_si256(reinterpret_cast<const __m256i*>(p + off + 96)));
  }
  const __m256i s = _mm256_add_epi64(_mm256_add_epi64(a0, a1), _mm256_add_epi64(a2, a3));
  alignas(32) uint64_t out[4];
  _mm256_store_si256(reinterpret_cast<__m256i*>(out), s);
  return out[0] + out[1] + out[2] + out[3];
}

void write_kernel(uint8_t* p, size_t bytes, uint64_t v) {
  const __m256i x = _mm256_set1_epi64x(static_cast<long long>(v));
  for (size_t off = 0; off + 128 <= bytes; off += 128) {
    _mm256_store_si256(reinterpret_cast<__m256i*>(p + off), x);
    _mm256_store_si256(reinterpret_cast<__m256i*>(p + off + 32), x);
    _mm256_store_si256(reinterpret_cast<__m256i*>(p + off + 64), x);
    _mm256_store_si256(reinterpret_cast<__m256i*>(p + off + 96), x);
  }
}

void copy_kernel(uint8_t* dst, const uint8_t* src, size_t bytes) {
  for (size_t off = 0; off + 128 <= bytes; off += 128) {
    const __m256i a = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + off));
    const __m256i b = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + off + 32));
    const __m256i c = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + off + 64));
    const __m256i d = _mm256_load_si256(reinterpret_cast<const __m256i*>(src + off + 96));
    _mm256_store_si256(reinterpret_cast<__m256i*>(dst + off), a);
    _mm256_store_si256(reinterpret_cast<__m256i*>(dst + off + 32), b);
    _mm256_store_si256(reinterpret_cast<__m256i*>(dst + off + 64), c);
    _mm256_store_si256(reinterpret_cast<__m256i*>(dst + off + 96), d);
  }
}

volatile uint64_t g_usink = 0;

std::vector<const CpuSet*> sets_of(const Topology& t, const CoreClass& c) {
  std::vector<const CpuSet*> v;
  for (uint32_t id : c.cpu_set_ids)
    if (const CpuSet* cs = t.find_cpu_set(id)) v.push_back(cs);
  return v;
}

// Two CPU sets on different physical cores of the class (nullptr if the class has only one core).
std::pair<const CpuSet*, const CpuSet*> two_cores(const Topology& t, const CoreClass& c) {
  const auto v = sets_of(t, c);
  for (size_t i = 1; i < v.size(); ++i)
    if (v[i]->core_index != v[0]->core_index || v[i]->group != v[0]->group) return {v[0], v[i]};
  return {v.empty() ? nullptr : v[0], nullptr};
}

void bench_bandwidth(const Topology& topo, const CpuBenchConfig& cfg, const Budget& budget, CpuBenchResult& r) {
  const size_t bytes = cfg.bandwidth_bytes & ~size_t{4095};
  VBuf src(bytes), dst(bytes);
  if (!src.p || !dst.p) {
    r.notes.push_back("bandwidth: buffer allocation failed");
    return;
  }
  struct Config {
    std::string label;
    std::vector<const CpuSet*> cpus;
  };
  std::vector<Config> configs;
  const auto pv = sets_of(topo, topo.performance_class());
  if (!pv.empty()) configs.push_back({"1xP", {pv[0]}});
  configs.push_back({"allP", pv});
  if (topo.is_hybrid()) configs.push_back({"allE", sets_of(topo, topo.efficiency_class())});
  std::vector<const CpuSet*> all;
  for (const auto& cs : topo.cpu_sets) all.push_back(&cs);
  configs.push_back({"all", all});

  bool faulted = false;
  for (const auto& c : configs) {
    if (c.cpus.empty()) continue;
    if (!budget.allows(bandwidth_config_estimate_s(bytes, cfg) + (faulted ? 0.0 : static_cast<double>(2 * bytes) * 2e-9))) {
      r.budget_exhausted = true;
      r.notes.push_back("bandwidth " + c.label + ": skipped (time budget)");
      continue;
    }
    PinnedTeam team(c.cpus);
    const size_t nt = c.cpus.size();
    const size_t slice = (bytes / nt) & ~size_t{4095};
    const size_t total = slice * nt;
    if (!faulted) {  // first touch (page faults) outside of any timed region
      team.run([&](size_t i) {
        write_kernel(src.bytes() + i * slice, slice, 1);
        write_kernel(dst.bytes() + i * slice, slice, 2);
      });
      faulted = true;
    }
    std::vector<double> rd, wr, cp;
    std::atomic<uint64_t> acc{0};
    for (int s = 0; s < cfg.samples && !budget.expired(); ++s) {
      const double tr = team.run([&](size_t i) {
        uint64_t sum = 0;
        for (int p = 0; p < cfg.bandwidth_passes; ++p) sum += read_kernel(src.bytes() + i * slice, slice);
        acc.fetch_add(sum, std::memory_order_relaxed);
      });
      const double tw = team.run([&](size_t i) {
        for (int p = 0; p < cfg.bandwidth_passes; ++p) write_kernel(dst.bytes() + i * slice, slice, static_cast<uint64_t>(p));
      });
      const double tc = team.run([&](size_t i) {
        for (int p = 0; p < cfg.bandwidth_passes; ++p) copy_kernel(dst.bytes() + i * slice, src.bytes() + i * slice, slice);
      });
      const double passes = static_cast<double>(cfg.bandwidth_passes);
      rd.push_back(passes * static_cast<double>(total) / tr);  // bytes/ns == GB/s
      wr.push_back(passes * static_cast<double>(total) / tw);
      cp.push_back(passes * 2.0 * static_cast<double>(total) / tc);
    }
    g_usink = acc.load();
    if (!team.all_pinned()) r.notes.push_back("bandwidth " + c.label + ": not every thread could be pinned");
    BandwidthPoint bp;
    bp.label = c.label;
    bp.threads = static_cast<uint32_t>(nt);
    bp.read_gbps = median(rd);
    bp.write_gbps = median(wr);
    bp.copy_gbps = median(cp);
    if (!rd.empty()) r.bandwidth.push_back(bp);
  }
}

void bench_pingpong(const Topology& topo, const CpuBenchConfig& cfg, const Budget& budget, CpuBenchResult& r) {
  struct Pair {
    std::string label;
    const CpuSet* a;
    const CpuSet* b;
  };
  std::vector<Pair> pairs;
  const auto [p0, p1] = two_cores(topo, topo.performance_class());
  if (p0 && p1) pairs.push_back({"P<->P", p0, p1});
  if (topo.is_hybrid()) {
    const auto [e0, e1] = two_cores(topo, topo.efficiency_class());
    if (p0 && e0) pairs.push_back({"P<->E", p0, e0});
    if (e0 && e1) pairs.push_back({"E<->E", e0, e1});
  }
  struct alignas(64) Line {
    std::atomic<uint64_t> v{0};
  };
  auto line = std::make_unique<Line>();
  for (const auto& pr : pairs) {
    if (budget.expired()) {
      r.budget_exhausted = true;
      r.notes.push_back("ping-pong " + pr.label + ": skipped (time budget)");
      continue;
    }
    PinnedTeam team({pr.a, pr.b});
    const uint64_t n = cfg.pingpong_round_trips;
    std::atomic<bool> abort{false};
    std::vector<double> v;
    for (int s = 0; s < cfg.samples && !budget.expired(); ++s) {
      line->v.store(0, std::memory_order_relaxed);
      team.run([&](size_t i) {
        uint64_t spins = 0;
        auto stuck = [&] { return (++spins & 0xFFFF) == 0 && (abort.load(std::memory_order_relaxed) || budget.expired()); };
        if (i == 0) {
          for (uint64_t k = 0; k < n; ++k) {
            line->v.store(2 * k + 1, std::memory_order_release);
            while (line->v.load(std::memory_order_acquire) != 2 * k + 2)
              if (stuck()) { abort.store(true); return; }
          }
        } else {
          for (uint64_t k = 0; k < n; ++k) {
            while (line->v.load(std::memory_order_acquire) != 2 * k + 1)
              if (stuck()) { abort.store(true); return; }
            line->v.store(2 * k + 2, std::memory_order_release);
          }
        }
      });
      if (abort.load()) break;
      // Thread 0 times n full round trips; one-way latency is half a round trip.
      v.push_back(qpc_to_ns(team.end(0) - team.start(0)) / static_cast<double>(n) / 2.0);
    }
    if (abort.load()) {
      r.budget_exhausted = true;
      r.notes.push_back("ping-pong " + pr.label + ": aborted (time budget)");
    }
    if (!team.all_pinned()) r.notes.push_back("ping-pong " + pr.label + ": not every thread could be pinned");
    if (!v.empty()) r.pingpong.push_back({pr.label, pr.a->id, pr.b->id, median(v)});
  }
}

}  // namespace

CpuBenchConfig CpuBenchConfig::smoke() {
  CpuBenchConfig c;
  c.latency_sizes = {16u << 10, 1u << 20};
  c.latency_sample_ms = 2.0;
  c.compute_sample_ms = 2.0;
  c.bandwidth_bytes = size_t{8} << 20;
  c.bandwidth_passes = 1;
  c.pingpong_round_trips = 2000;
  c.samples = 3;
  c.time_budget_s = 20.0;
  return c;
}

uint64_t run_int_add_chain(uint64_t iterations) {
  AddChainJit jit;
  if (!jit.ok() || iterations == 0) return 0;
  return jit(iterations);
}

CpuBenchResult run_cpu_bench(const CpuBenchConfig& cfg, const Topology& topo) {
  CpuBenchResult r;
  const Budget budget(cfg.time_budget_s);
  Stopwatch total;

  // Representative CPU set of each class: the first one (lowest id) of the class.
  std::vector<std::pair<const CoreClass*, const CpuSet*>> reps;
  for (const auto& c : topo.classes)
    if (!c.cpu_set_ids.empty())
      if (const CpuSet* cs = topo.find_cpu_set(c.cpu_set_ids.front())) reps.push_back({&c, cs});
  for (const auto& [cls, cs] : reps) {
    ClassBench cb;
    cb.class_name = cls->name;
    cb.efficiency_class = cls->efficiency_class;
    cb.cpu_set_id = cs->id;
    r.classes.push_back(cb);
  }

  if (cfg.run_latency) {
    uint64_t seed = 0x243F6A8885A308D3ull;
    for (const size_t sz : cfg.latency_sizes) {
      if (!budget.allows(latency_step_estimate_s(sz, reps.size(), cfg))) {
        r.budget_exhausted = true;
        r.notes.push_back("latency " + std::to_string(sz) + " B: skipped (time budget)");
        continue;
      }
      VBuf buf(std::max<size_t>(sz, 2 * kLine));
      if (!build_chain(buf, seed += 0x9E3779B97F4A7C15ull)) {
        r.notes.push_back("latency " + std::to_string(sz) + " B: allocation failed");
        continue;
      }
      for (size_t k = 0; k < reps.size(); ++k) {
        double ns = 0;
        bool pinned = false;
        run_pinned(*reps[k].second, [&](bool p) {
          pinned = p;
          ns = measure_latency(buf.p, buf.n / kLine, cfg, budget);
        });
        r.classes[k].pinned = pinned;
        if (ns > 0) r.classes[k].latency.push_back({sz, ns});
      }
    }
  }

  if (cfg.run_compute) {
    AddChainJit jit;
    for (size_t k = 0; k < reps.size(); ++k) {
      if (!budget.allows(0.2 + 2.0 * cfg.samples * cfg.compute_sample_ms * 1e-3)) {
        r.budget_exhausted = true;
        r.notes.push_back("compute " + r.classes[k].class_name + ": skipped (time budget)");
        continue;
      }
      run_pinned(*reps[k].second, [&](bool p) {
        r.classes[k].pinned = r.classes[k].pinned || p;
        if (jit.ok()) {
          r.classes[k].int_add_verified = jit(1000) == 1000u * AddChainJit::kAddsPerIter;
          r.classes[k].int_add_per_ns = measure_rate([&](uint64_t it) { g_usink = jit(it); },
                                                     AddChainJit::kAddsPerIter, cfg.compute_sample_ms, cfg.samples, budget);
        }
        r.classes[k].fma_gflops = measure_rate([](uint64_t it) { g_fsink = fma_kernel(it); },
                                               2.0 * 8.0 * kFmaAccumulators, cfg.compute_sample_ms, cfg.samples, budget);
      });
    }
    if (!jit.ok()) r.notes.push_back("int_add: JIT buffer could not be created");
  }

  if (cfg.run_bandwidth) bench_bandwidth(topo, cfg, budget, r);
  if (cfg.run_pingpong) bench_pingpong(topo, cfg, budget, r);

  r.elapsed_s = total.elapsed_ms() / 1000.0;
  return r;
}

json::Value to_json(const CpuBenchResult& r) {
  json::Value v;
  v["elapsed_s"] = r.elapsed_s;
  v["budget_exhausted"] = r.budget_exhausted;
  v["method"]["latency"] = "random single-cycle pointer chase over 64B lines, 4KiB pages (includes TLB misses), median ns/load";
  v["method"]["int_add"] = "JIT chain of dependent 64-bit adds, adds per ns (~effective GHz), median";
  v["method"]["fma"] = "AVX2 FP32 FMA, 12 independent ymm accumulators, single thread, median GFLOPS";
  v["method"]["bandwidth"] = "AVX2 temporal loads/stores, hard-pinned threads, median GB/s (copy = read+write bytes)";
  v["method"]["pingpong"] = "shared cache line, one-way = round trip / 2, median ns";
  json::Value classes = json::Value::array();
  for (const auto& c : r.classes) {
    json::Value j;
    j["class"] = c.class_name;
    j["efficiency_class"] = c.efficiency_class;
    j["cpu_set_id"] = c.cpu_set_id;
    j["pinned"] = c.pinned;
    json::Value lat = json::Value::array();
    for (const auto& p : c.latency) {
      json::Value e;
      e["bytes"] = static_cast<uint64_t>(p.bytes);
      e["ns_per_load"] = p.ns_per_load;
      lat.push(std::move(e));
    }
    j["latency"] = std::move(lat);
    j["int_add_per_ns"] = c.int_add_per_ns;
    j["int_add_verified"] = c.int_add_verified;
    j["fma_gflops"] = c.fma_gflops;
    classes.push(std::move(j));
  }
  v["classes"] = std::move(classes);
  json::Value bw = json::Value::array();
  for (const auto& b : r.bandwidth) {
    json::Value j;
    j["label"] = b.label;
    j["threads"] = b.threads;
    j["read_gbps"] = b.read_gbps;
    j["write_gbps"] = b.write_gbps;
    j["copy_gbps"] = b.copy_gbps;
    bw.push(std::move(j));
  }
  v["bandwidth"] = std::move(bw);
  json::Value pp = json::Value::array();
  for (const auto& p : r.pingpong) {
    json::Value j;
    j["pair"] = p.label;
    j["cpu_set_a"] = p.cpu_set_a;
    j["cpu_set_b"] = p.cpu_set_b;
    j["one_way_ns"] = p.one_way_ns;
    pp.push(std::move(j));
  }
  v["pingpong"] = std::move(pp);
  json::Value notes = json::Value::array();
  for (const auto& n : r.notes) notes.push(n);
  v["notes"] = std::move(notes);
  return v;
}

}  // namespace vi::runtime
