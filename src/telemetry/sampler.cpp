// Sampler: one thread per periodic source + power notifications, all collected into one TelemetryLog.
//
// Threads: each source is opened, sampled and closed on its own thread (measured: IGCL's call latency has a ~26 ms
// p99 tail and PDH collects spike to ~31 ms, docs/research/PHASE1_RESEARCH_DIGEST.md; sharing a thread would distort
// the other cadences). Every thread is placed on the efficiency core class with EcoQoS: the sampler must stay off the
// P-cores and cost as little of the shared 17-37 W package budget (docs/KNOWLEDGE_INDEX.md §6.2) as possible
// (it only waits on timers and makes short system calls; the LP-E island has no L3, which these threads do not
// need). Pacing uses a high-resolution waitable timer waited together with a stop event: no spinning, and stop()
// never waits a full battery period. All rates are later computed from the SOURCE timestamps, so wake-up jitter does
// not bias any result.
#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "internal.h"
#include "power_watch.h"
#include "vi/core/log.h"
#include "vi/core/timer.h"
#include "vi/core/win.h"
#include "vi/runtime/thread_policy.h"
#include "vi/runtime/topology.h"
#include "vi/telemetry/sources.h"

namespace vi::telemetry {

std::optional<Luid> default_adapter_luid(std::string* description) {
  Microsoft::WRL::ComPtr<IDXGIFactory6> f6;
  if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f6))) || !f6) return std::nullopt;
  // Any failure ends the scan (DXGI_ERROR_NOT_FOUND is the normal end).
  for (UINT i = 0;; ++i) {
    Microsoft::WRL::ComPtr<IDXGIAdapter1> a;
    if (FAILED(f6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a))) || !a)
      break;
    DXGI_ADAPTER_DESC1 d{};
    if (FAILED(a->GetDesc1(&d))) continue;
    if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;  // Microsoft Basic Render Driver
    if (description) *description = to_utf8(d.Description);
    return detail::to_luid(d.AdapterLuid);
  }
  return std::nullopt;
}

namespace {

std::unique_ptr<Source> make_source(SourceKind k, std::optional<Luid> adapter, const std::atomic<uint32_t>* target) {
  switch (k) {
    case SourceKind::Emi: return make_emi_source();
    case SourceKind::Igcl: return make_igcl_source(adapter);
    case SourceKind::Pdh: return make_pdh_source(adapter, target);
    case SourceKind::Battery: return make_battery_source();
    case SourceKind::PowerMode: break;
  }
  return nullptr;
}

// A periodic source and the promise its thread fulfils once open() returned. Both stay alive until the thread is
// joined (the promise object must outlive its set_value call).
struct Pending {
  std::unique_ptr<Source> src;
  std::promise<SourceInfo> promise;
  std::future<SourceInfo> future;
};

struct Periodic {
  SourceKind kind;
  bool enabled;
  double hz;
};

std::vector<Periodic> periodic_sources(const SamplerConfig& c) {
  return {{SourceKind::Emi, c.emi, c.emi_hz},
          {SourceKind::Igcl, c.igcl, c.igcl_hz},
          {SourceKind::Pdh, c.pdh, c.pdh_hz},
          {SourceKind::Battery, c.battery, c.battery_hz}};
}

SourceInfo disabled_info(SourceKind k, std::string reason) {
  SourceInfo i;
  i.kind = k;
  i.reason = std::move(reason);
  return i;
}

bool valid_rate(double hz) { return std::isfinite(hz) && hz > 0 && hz <= 1000; }

// vi::json::Value copies share their containers (json.h aliasing warning): every SourceInfo that crosses the
// sampler's boundary (start() result, the internal log, snapshot()) gets its own deep copy of `meta`, so stop()
// adding "sample_failures" never races with, or leaks into, a caller's copy.
SourceInfo detached(const SourceInfo& s) {
  SourceInfo c = s;
  c.meta = s.meta.clone();
  return c;
}

}  // namespace

struct Sampler::Impl {
  SamplerConfig cfg;
  mutable std::mutex mu;
  TelemetryLog log;
  std::atomic<uint32_t> target_pid{0};
  UniqueHandle stop_event;
  UniqueHandle go_event;
  std::vector<std::thread> threads;
  std::vector<std::unique_ptr<Pending>> pending;
  std::atomic<uint64_t> failures[4] = {};
  detail::PowerWatch power;
  std::atomic<bool> running{false};  // read by running() from any thread

  void thread_main(Source* src, double hz, size_t slot, std::promise<SourceInfo>* promise) {
    const std::wstring name = std::wstring(L"vi.telemetry.") + to_wide(to_string(src->kind()));
    json::Value thread_meta = json::Value::object();
    try {
      runtime::ThreadPolicy pol;
      pol.name = name;
      if (cfg.place_on_efficiency_class) {
        pol.efficiency_class = runtime::system_topology().efficiency_class().efficiency_class;
        pol.qos = runtime::QosLevel::Eco;
      }
      const auto pr = runtime::apply_thread_policy(pol);
      thread_meta["efficiency_class"] = pol.efficiency_class ? json::Value(static_cast<uint64_t>(*pol.efficiency_class))
                                                             : json::Value(nullptr);
      thread_meta["qos"] = pol.qos ? runtime::to_string(*pol.qos) : "default";
      thread_meta["policy_ok"] = pr.ok;
    } catch (const std::exception& e) {
      thread_meta["policy_error"] = e.what();
    }
    SourceInfo info;
    try {
      info = src->open();
    } catch (const std::exception& e) {
      info = disabled_info(src->kind(), std::string("open() threw: ") + e.what());
    }
    if (info.meta.is_null()) info.meta = json::Value::object();
    info.meta["thread"] = thread_meta;
    info.hz = hz;
    const bool ok = info.available;
    promise->set_value(std::move(info));  // `promise` must not be touched after this line
    if (ok) {
      try {
        const HANDLE waits[2] = {stop_event.get(), go_event.get()};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (w == WAIT_OBJECT_0 + 1) {
          detail::StoppableTimer timer;
          const int64_t period = std::max<int64_t>(1, static_cast<int64_t>(static_cast<double>(qpc_frequency()) / hz));
          int64_t deadline = qpc_now();
          for (;;) {
            RawSample s;
            if (src->sample(s)) {
              std::lock_guard lock(mu);
              log.samples.push_back(std::move(s));
            } else {
              failures[slot].fetch_add(1, std::memory_order_relaxed);
            }
            deadline += period;
            const int64_t now = qpc_now();
            if (deadline < now) deadline = now;  // overran (slow call): no catch-up burst
            if (!timer.wait_until_qpc(deadline, stop_event.get())) break;
          }
        }
      } catch (const std::exception& e) {
        VI_ERROR("telemetry %s sampler stopped: %s", to_string(src->kind()), e.what());
      }
    }
    src->close();
  }
};

Sampler::Sampler(SamplerConfig cfg) : impl_(std::make_unique<Impl>()) { impl_->cfg = std::move(cfg); }

Sampler::~Sampler() { stop(); }

bool Sampler::running() const { return impl_->running; }

void Sampler::set_target_pid(std::optional<uint32_t> pid) { impl_->target_pid.store(pid.value_or(0)); }

std::vector<SourceInfo> Sampler::start() {
  Impl& m = *impl_;
  if (m.running) throw std::logic_error("vi::telemetry::Sampler::start: already running");
  {
    std::lock_guard lock(m.mu);
    m.log = TelemetryLog{};
    m.log.qpc_freq = qpc_frequency();
  }
  for (auto& f : m.failures) f.store(0);
  m.target_pid.store(m.cfg.target_pid.value_or(0));
  m.stop_event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  m.go_event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!m.stop_event || !m.go_event) throw std::runtime_error("vi::telemetry::Sampler::start: CreateEventW failed");

  std::optional<Luid> adapter = m.cfg.adapter_luid;
  if (!adapter && (m.cfg.igcl || m.cfg.pdh)) adapter = default_adapter_luid();

  std::vector<SourceInfo> infos;
  const auto periodic = periodic_sources(m.cfg);
  try {
    for (size_t slot = 0; slot < periodic.size(); ++slot) {
      const auto& p = periodic[slot];
      if (!p.enabled || !valid_rate(p.hz)) continue;
      auto pe = std::make_unique<Pending>();
      pe->src = make_source(p.kind, adapter, &m.target_pid);
      pe->future = pe->promise.get_future();
      Pending* raw = pe.get();
      m.pending.push_back(std::move(pe));
      m.threads.emplace_back([&m, raw, hz = p.hz, slot] { m.thread_main(raw->src.get(), hz, slot, &raw->promise); });
    }
  } catch (...) {
    stop();  // joins whatever was started (go_event is never set: they exit after open)
    throw;
  }
  // From here on the source threads exist: any exception (power registration, JSON allocation, ...) must join them
  // before it leaves start(), or a later start() would replace the events those threads still wait on.
  try {
    // Wait for every source to report (each opens on its own thread).
    for (const auto& p : periodic) {
      if (!p.enabled) {
        infos.push_back(disabled_info(p.kind, "disabled by configuration"));
        continue;
      }
      if (!valid_rate(p.hz)) {
        infos.push_back(disabled_info(p.kind, "invalid sampling rate (0 < hz <= 1000)"));
        continue;
      }
      for (auto& pe : m.pending)
        if (pe->src->kind() == p.kind) infos.push_back(pe->future.get());
    }
    if (m.cfg.power_mode) {
      infos.push_back(m.power.start([&m](const PowerEvent& ev) {
        std::lock_guard lock(m.mu);
        m.log.power_events.push_back(ev);
      }));
    } else {
      infos.push_back(disabled_info(SourceKind::PowerMode, "disabled by configuration"));
    }
    std::lock_guard lock(m.mu);
    m.log.sources.clear();
    for (const auto& i : infos) m.log.sources.push_back(detached(i));
  } catch (...) {
    stop();  // go_event never set: every thread leaves after open() and closes its source
    throw;
  }
  m.running = true;
  SetEvent(m.go_event.get());
  return infos;
}

void Sampler::stop() {
  Impl& m = *impl_;
  if (m.threads.empty() && !m.running) return;
  if (m.stop_event) SetEvent(m.stop_event.get());
  for (auto& t : m.threads)
    if (t.joinable()) t.join();
  m.threads.clear();
  m.power.stop();
  {
    std::lock_guard lock(m.mu);
    const auto periodic = periodic_sources(m.cfg);
    for (size_t slot = 0; slot < periodic.size(); ++slot)
      for (auto& s : m.log.sources)
        if (s.kind == periodic[slot].kind && s.available)
          s.meta["sample_failures"] = m.failures[slot].load();
  }
  m.pending.clear();
  m.running = false;
}

TelemetryLog Sampler::snapshot() const {
  std::lock_guard lock(impl_->mu);
  TelemetryLog copy;
  copy.qpc_freq = impl_->log.qpc_freq;
  copy.sources.reserve(impl_->log.sources.size());
  for (const auto& s : impl_->log.sources) copy.sources.push_back(detached(s));
  copy.samples = impl_->log.samples;
  copy.power_events = impl_->log.power_events;
  return copy;
}

std::vector<SourceInfo> probe_sources(const SamplerConfig& cfg) {
  std::vector<SourceInfo> out;
  std::optional<Luid> adapter = cfg.adapter_luid;
  if (!adapter && (cfg.igcl || cfg.pdh)) adapter = default_adapter_luid();
  std::atomic<uint32_t> target{cfg.target_pid.value_or(0)};
  for (const auto& p : periodic_sources(cfg)) {
    if (!p.enabled) {
      out.push_back(disabled_info(p.kind, "disabled by configuration"));
      continue;
    }
    auto src = make_source(p.kind, adapter, &target);
    SourceInfo info;
    try {
      info = src->open();
    } catch (const std::exception& e) {
      info = disabled_info(p.kind, std::string("open() threw: ") + e.what());
    }
    info.hz = p.hz;
    src->close();
    out.push_back(std::move(info));
  }
  if (cfg.power_mode) {
    detail::PowerWatch w;
    out.push_back(w.start([](const PowerEvent&) {}));
    w.stop();
  } else {
    out.push_back(disabled_info(SourceKind::PowerMode, "disabled by configuration"));
  }
  return out;
}

}  // namespace vi::telemetry
