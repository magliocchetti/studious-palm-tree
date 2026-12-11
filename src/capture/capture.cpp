// EtwPresentCapture: session lifecycle, the two worker threads and the stop/drain protocol
// (docs/PHASE1_DESIGN.md "capture" (4)). PresentMon types stay behind detail::PmSession (pm_adapter/).
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

#include "internal.h"
#include "vi/capture/capture.h"
#include "vi/core/log.h"
#include "vi/core/win.h"
#include "vi/runtime/thread_policy.h"
#include "vi/runtime/topology.h"

#if VI_CAPTURE_HAVE_PM
// The shim (src/capture/pm_shim) is the same header the vendored code compiles against: its inline sink
// variable is shared, so installing the sink here routes PresentData's warnings to vi::log.
#include "IntelPresentMon/CommonUtilities/log/Log.h"
#include "pm_adapter/pm_session.h"
#endif

#ifndef VI_CAPTURE_PM_COMMIT
#define VI_CAPTURE_PM_COMMIT ""
#endif

namespace vi::capture {

bool presentmon_available() { return VI_CAPTURE_HAVE_PM != 0; }
std::string_view presentmon_commit() { return VI_CAPTURE_PM_COMMIT; }

namespace {

// Both capture threads: soft affinity to the efficiency core class, default QoS. On the Core Ultra 7 258V the
// LP-E cores (logical 4-7) have no L3, so the consumer never evicts the game's 12 MB P-core L3 (STATE.md,
// docs/HARDWARE_PROFILE.md). Never EcoQoS (throttled threads risk ETW buffer loss), never TIME_CRITICAL.
void apply_capture_thread_policy(const wchar_t* name) {
  runtime::ThreadPolicy policy;
  policy.name = name;
  try {
    policy.efficiency_class = runtime::system_topology().efficiency_class().efficiency_class;
  } catch (const std::exception&) {
    // Topology unavailable: leave the affinity to the OS.
  }
  policy.qos = runtime::QosLevel::Default;
  (void)runtime::apply_thread_policy(policy);
}

bool is_power_of_two(size_t v) { return v != 0 && (v & (v - 1)) == 0; }

// PresentData keeps process-global state: PresentEvent ids come from a non-atomic process-wide counter
// (PresentMonTraceConsumer.cpp:27, gNextFrameId) and Debug.cpp stores the session's timestamp base globally.
// Two concurrent sessions in one process would race on them, so only one capture runs at a time.
std::atomic<bool> g_capture_active{false};

#if VI_CAPTURE_HAVE_PM
// PresentData errors -> vi::log Error; its warnings (e.g. InterPresentActivity's per-present diagnostics, which
// repeat for every frame of some traces) -> vi::log Debug, visible only when the executable raises verbosity.
void forward_presentdata_log(pmon::util::log::Level level, const char* file, int line,
                             const std::string& text) noexcept {
  using L = pmon::util::log::Level;
  const auto vl = level <= L::Error ? vi::log::Level::Error : vi::log::Level::Debug;
  if (static_cast<int>(vl) >= static_cast<int>(vi::log::level())) {
    vi::log::write(vl, file, line, "PresentData: %s", text.c_str());
  }
}

Error make_start_error(uint32_t code, bool realtime) {
  Error e;
  e.code = code;
  switch (code) {
    case ERROR_ACCESS_DENIED:
      e.message = "real-time ETW needs Performance Log Users or elevation";
      e.owner_action = probe_capture_privilege().owner_action;
      if (e.owner_action.empty()) {
        e.owner_action = "join 'Performance Log Users' (S-1-5-32-559) and sign out/in, or run elevated";
      }
      break;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
      e.message = realtime ? "failed to start the trace session: " + win32_error_string(code) : "ETL file not found";
      break;
    case ERROR_FILE_CORRUPT:
      e.message = "invalid ETL file";
      break;
    case ERROR_BAD_PATHNAME:
      e.message = "invalid ETW session name";
      break;
    case ERROR_ALREADY_EXISTS:
      e.message = "an ETW session with this name is already running (not stale, or could not be stopped)";
      break;
    default:
      e.message = "failed to start the trace session: " + win32_error_string(code);
      break;
  }
  return e;
}
#endif  // VI_CAPTURE_HAVE_PM

}  // namespace

struct EtwPresentCapture::Impl {
  CaptureConfig config;
  std::wstring session_name;
  bool realtime = false;
  bool started = false;
  bool stopped = false;
  bool name_registered = false;
  bool holds_process_slot = false;  // owns g_capture_active

  void release_process_slot() {
    if (holds_process_slot) {
      g_capture_active.store(false, std::memory_order_release);
      holds_process_slot = false;
    }
  }

#if VI_CAPTURE_HAVE_PM
  detail::PmSession pm;
#endif
  std::thread consumer_thread;
  std::thread poll_thread;
  std::atomic<bool> consumer_done{false};
  std::atomic<uint32_t> trace_status{0};
  std::atomic<uint64_t> released_at_end{0};    // Health::released_at_end
  std::atomic<uint64_t> incomplete_at_end{0};  // Health::incomplete_at_end

  mutable std::mutex mu;  // pending, progress, wake
  std::condition_variable cv;
  std::vector<FrameRecord> pending;
  // Per (pid, swap chain): largest PresentStartTime dequeued and emitted. The drain criterion of stop().
  std::map<detail::StreamKey, detail::StreamProgress> progress;
  bool wake = false;

  void poll_loop() {
    apply_capture_thread_policy(L"vi_capture poll");
#if VI_CAPTURE_HAVE_PM
    // Real-time names of pids without a process event: one Toolhelp32 snapshot per pass, taken lazily.
    std::optional<std::vector<detail::ProcessEntry>> snapshot;
    const detail::NameLookup lookup = [&snapshot](uint32_t pid) -> std::wstring {
      if (!snapshot) snapshot = detail::snapshot_processes().value_or(std::vector<detail::ProcessEntry>{});
      for (const auto& p : *snapshot) {
        if (p.pid == pid) return p.exe;
      }
      return {};
    };
    const auto period = std::chrono::milliseconds(std::max<uint32_t>(1, config.poll_ms));
    const detail::NameLookup no_lookup;
    std::vector<FrameRecord> batch;
    detail::PmSession::SeenStarts seen;
    for (;;) {
      // Read the flag BEFORE dequeuing: the pass after the consumer thread ended sees every completed present.
      const bool done = consumer_done.load(std::memory_order_acquire);
      snapshot.reset();
      batch.clear();
      seen.clear();
      pm.pump(batch, realtime ? lookup : no_lookup, &seen);
      if (done && realtime) {
        // ProcessTrace has returned: nothing can complete or release a present any more. Release what PresentData
        // still defers (EtwPresentCapture::stop, pm_session.cpp release_deferred_at_end) and run it through the
        // same metrics pass.
        const detail::PmSession::EndOfTrace end = pm.release_deferred_at_end();
        released_at_end.store(end.released, std::memory_order_relaxed);
        incomplete_at_end.store(end.incomplete, std::memory_order_relaxed);
        pm.pump(batch, lookup, &seen);
      }
      (void)pm.query_etw();  // tracks the peak buffer fill while running
      if (!batch.empty() || !seen.empty()) {
        std::lock_guard lk(mu);
        for (const auto& [key, start] : seen) {
          auto& p = progress[key];
          p.last_seen_start = std::max(p.last_seen_start, start);
        }
        for (const auto& r : batch) {
          auto& p = progress[{r.process_id, r.swap_chain_address}];
          p.last_emitted_start = std::max<uint64_t>(p.last_emitted_start, r.present_start_qpc);
        }
        pending.insert(pending.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
        cv.notify_all();
      }
      if (done) break;
      std::unique_lock lk(mu);
      cv.wait_for(lk, period, [&] { return wake || consumer_done.load(std::memory_order_acquire); });
      wake = false;
    }
#endif
  }

  void consumer_loop() {
    apply_capture_thread_policy(L"vi_capture etw");
#if VI_CAPTURE_HAVE_PM
    trace_status.store(pm.process_trace(), std::memory_order_release);
#endif
    {
      std::lock_guard lk(mu);
      consumer_done.store(true, std::memory_order_release);
    }
    cv.notify_all();
  }
};

namespace detail {

bool drain_complete(const std::map<StreamKey, StreamProgress>& streams, uint64_t boundary, uint64_t deferral_ticks) {
  if (streams.empty()) return false;
  for (const auto& entry : streams) {
    const StreamProgress& p = entry.second;
    if (p.last_emitted_start >= boundary) continue;  // reported through the boundary
    // Idle: nothing dequeued in (boundary - deferral, boundary). Written without overflow.
    if (p.last_seen_start < boundary && boundary - p.last_seen_start > deferral_ticks) continue;
    return false;
  }
  return true;
}

}  // namespace detail

EtwPresentCapture::EtwPresentCapture() : impl_(std::make_unique<Impl>()) {}

EtwPresentCapture::~EtwPresentCapture() { stop(); }

std::expected<void, Error> EtwPresentCapture::start(const CaptureConfig& config_in) {
  auto& s = *impl_;
  if (s.started) return std::unexpected(Error{ERROR_ALREADY_INITIALIZED, "capture already started", {}});

  CaptureConfig c = config_in;
  {
    // Pids given to add_target_pid() before start() join the filter.
    std::lock_guard lk(s.mu);
    for (uint32_t pid : s.config.target_pids) {
      if (std::find(c.target_pids.begin(), c.target_pids.end(), pid) == c.target_pids.end()) {
        c.target_pids.push_back(pid);
      }
    }
  }
  // PresentMon console rules (CommandLine.cpp): GPU tracking needs display tracking; video needs GPU tracking.
  if (c.track_gpu) c.track_display = true;
  if (!c.track_gpu) c.track_gpu_video = false;
  if (!is_power_of_two(c.ring_size) || c.ring_size > (size_t{1} << 20)) {
    return std::unexpected(Error{ERROR_INVALID_PARAMETER, "ring_size must be a power of two <= 1048576", {}});
  }
  if (!std::isfinite(c.deferral_s) || c.deferral_s < 0.0 || c.deferral_s > 60.0) {
    return std::unexpected(Error{ERROR_INVALID_PARAMETER, "deferral_s must be within [0, 60]", {}});
  }
  if (c.poll_ms == 0 || c.poll_ms > 10000) {
    return std::unexpected(Error{ERROR_INVALID_PARAMETER, "poll_ms must be within [1, 10000]", {}});
  }
  s.realtime = c.etl_in.empty();
  if (!s.realtime) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(c.etl_in, ec)) {
      return std::unexpected(Error{ERROR_FILE_NOT_FOUND, "ETL file not found", {}});
    }
  }
  if (c.session_name.empty()) c.session_name = std::wstring(kSessionPrefix) + std::to_wstring(GetCurrentProcessId());
  if (c.session_name.size() > 1000) {
    return std::unexpected(Error{ERROR_BAD_PATHNAME, "ETW session name too long", {}});
  }

#if !VI_CAPTURE_HAVE_PM
  return std::unexpected(Error{ERROR_NOT_SUPPORTED,
                               "this build has no PresentMon subset (third_party/GameTechDev__PresentMon absent)",
                               "promote PresentMon v2.6.1 (vendor_intake) and reconfigure"});
#else
  bool expected = false;
  if (!g_capture_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
    return std::unexpected(Error{ERROR_BUSY,
                                 "another capture is active in this process (PresentData keeps process-global "
                                 "state: one capture at a time)",
                                 {}});
  }
  s.holds_process_slot = true;
  if (!pmon::util::log::GetSink()) pmon::util::log::SetSink(&forward_presentdata_log);
  // Real-time: register the name BEFORE StartTraceW, so a stop_stale_sessions() running on another thread of this
  // process can never stop the session between its creation and its registration (pid == own pid, not owned).
  auto own_name = [&s, &c](bool own) {
    if (!s.realtime || own == s.name_registered) return;
    if (own) {
      (void)detail::register_session_name(c.session_name);
    } else {
      detail::unregister_session_name(c.session_name);
    }
    s.name_registered = own;
  };
  uint32_t status = ERROR_SUCCESS;
  try {
    own_name(true);
    status = s.pm.start(c, c.session_name);
    if (status == ERROR_ALREADY_EXISTS && s.realtime && c.stop_stale_on_conflict) {
      // A session of that name survives from a crashed run: stop stale sessions once, retry once. StartTraceW did
      // not create ours, so unregister the name meanwhile: a leftover "VI-Capture-<own pid>" (pid reuse) is stale.
      own_name(false);
      const auto report = stop_stale_sessions(kSessionPrefix);
      for (const auto& d : report.decisions) {
        if (d.stop) VI_INFO("vi_capture: stopped stale ETW session (%s)", d.reason.c_str());
      }
      own_name(true);
      status = s.pm.start(c, c.session_name);
    }
  } catch (...) {
    // Exception safety (e.g. std::bad_alloc while PresentData allocates its ring or provider filters): never keep
    // the process slot or the name registration (the destructor would not release them: started is still false).
    // PmSession::start has already stopped any ETW session it created before the exception.
    own_name(false);
    s.release_process_slot();
    throw;
  }
  if (status != ERROR_SUCCESS) {
    own_name(false);
    s.release_process_slot();
    return std::unexpected(make_start_error(status, s.realtime));
  }

  s.config = c;
  s.session_name = c.session_name;
  s.started = true;
  try {
    s.consumer_thread = std::thread([&s] { s.consumer_loop(); });
    s.poll_thread = std::thread([&s] { s.poll_loop(); });
  } catch (const std::exception& e) {
    // std::system_error, or std::bad_alloc for the thread state. Unwind without leaking the ETW session. During ETL
    // replay the consumer may wait for the dequeuer (offline backpressure), so drain here until it has returned:
    // joining it without a dequeuer could block forever.
    s.pm.stop();
    if (s.consumer_thread.joinable()) {
      std::vector<FrameRecord> discard;
      while (!s.consumer_done.load(std::memory_order_acquire)) {
        discard.clear();
        s.pm.pump(discard, {});
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      s.consumer_thread.join();
    }
    if (s.name_registered) {
      detail::unregister_session_name(s.session_name);
      s.name_registered = false;
    }
    s.release_process_slot();
    s.stopped = true;
    return std::unexpected(Error{ERROR_NOT_ENOUGH_MEMORY, std::string("cannot create the capture threads: ") + e.what(), {}});
  }
  return {};
#endif
}

void EtwPresentCapture::add_target_pid(uint32_t pid) {
#if VI_CAPTURE_HAVE_PM
  impl_->pm.add_target_pid(pid);
#else
  (void)pid;
#endif
  std::lock_guard lk(impl_->mu);
  if (std::find(impl_->config.target_pids.begin(), impl_->config.target_pids.end(), pid) ==
      impl_->config.target_pids.end()) {
    impl_->config.target_pids.push_back(pid);
  }
}

size_t EtwPresentCapture::poll(std::vector<FrameRecord>& out) {
  std::lock_guard lk(impl_->mu);
  const size_t n = impl_->pending.size();
  out.insert(out.end(), std::make_move_iterator(impl_->pending.begin()), std::make_move_iterator(impl_->pending.end()));
  impl_->pending.clear();
  return n;
}

bool EtwPresentCapture::finished() const {
  return impl_->stopped || impl_->consumer_done.load(std::memory_order_acquire);
}

bool EtwPresentCapture::wait_until_finished(uint32_t timeout_ms) {
  auto& s = *impl_;
  if (!s.started) return s.stopped;
  std::unique_lock lk(s.mu);
  s.cv.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                [&] { return s.consumer_done.load(std::memory_order_acquire); });
  return s.consumer_done.load(std::memory_order_acquire) || s.stopped;
}

void EtwPresentCapture::stop(std::optional<int64_t> drain_until_qpc) {
  auto& s = *impl_;
  if (!s.started || s.stopped) return;
#if VI_CAPTURE_HAVE_PM
  if (drain_until_qpc && !s.consumer_done.load(std::memory_order_acquire)) {
    // PresentEvents complete up to mDeferralTimeLimit late: keep polling until the window's presents are out.
    const auto budget = std::chrono::duration<double>(s.config.deferral_s) +
                        2 * std::chrono::milliseconds(s.config.poll_ms);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::nanoseconds>(budget);
    const uint64_t boundary = static_cast<uint64_t>(std::max<int64_t>(0, *drain_until_qpc));
    const uint64_t deferral_ticks =
        static_cast<uint64_t>(s.config.deferral_s * static_cast<double>(s.pm.qpc_frequency()));
    std::unique_lock lk(s.mu);
    while (!detail::drain_complete(s.progress, boundary, deferral_ticks) &&
           !s.consumer_done.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
      s.cv.wait_until(lk, std::min(deadline, std::chrono::steady_clock::now() +
                                                 std::chrono::milliseconds(s.config.poll_ms)));
    }
  }
  // Ends ProcessTrace (real-time: after the buffers it holds; ETL: after the current buffer). The poll thread
  // keeps dequeuing until the consumer thread is gone, so offline backpressure cannot deadlock the join.
  s.pm.stop();
  {
    std::lock_guard lk(s.mu);
    s.wake = true;
  }
  s.cv.notify_all();
#else
  (void)drain_until_qpc;
#endif
  if (s.consumer_thread.joinable()) s.consumer_thread.join();
  if (s.poll_thread.joinable()) s.poll_thread.join();
  if (s.name_registered) {
    detail::unregister_session_name(s.session_name);
    s.name_registered = false;
  }
  s.release_process_slot();
  s.stopped = true;
}

bool EtwPresentCapture::running() const { return impl_->started && !impl_->stopped; }

Health EtwPresentCapture::health() const {
  Health h;
#if VI_CAPTURE_HAVE_PM
  const auto etw = impl_->pm.query_etw();
  h.events_lost = etw.events_lost;
  h.buffers_lost = etw.buffers_lost;
  h.max_buffer_fill_pct = etw.buffer_fill_pct;
  h.overflowed_presents = impl_->pm.overflowed_presents();
  h.released_at_end = impl_->released_at_end.load(std::memory_order_relaxed);
  h.incomplete_at_end = impl_->incomplete_at_end.load(std::memory_order_relaxed);
#endif
  return h;
}

std::unordered_map<uint32_t, std::string> EtwPresentCapture::process_names() const {
#if VI_CAPTURE_HAVE_PM
  return impl_->pm.process_names();
#else
  return {};
#endif
}

int64_t EtwPresentCapture::qpc_frequency() const {
#if VI_CAPTURE_HAVE_PM
  return impl_->pm.qpc_frequency();
#else
  return 0;
#endif
}

int64_t EtwPresentCapture::session_start_qpc() const {
#if VI_CAPTURE_HAVE_PM
  return impl_->pm.start_qpc();
#else
  return 0;
#endif
}

const CaptureConfig& EtwPresentCapture::config() const { return impl_->config; }

uint32_t EtwPresentCapture::process_trace_status() const {
  return impl_->trace_status.load(std::memory_order_acquire);
}

}  // namespace vi::capture
