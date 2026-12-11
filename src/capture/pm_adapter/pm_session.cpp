// PresentMon adapter: drives PMTraceConsumer / PMTraceSession (PresentData) and the metrics calculator (mc/) and
// turns their output into vi::capture::FrameRecord. Together with strings.cpp this is the only part of
// vi_capture that includes PresentMon headers (docs/PHASE1_DESIGN.md "capture" (2), (4)).
//
// The per-batch algorithm reproduces the PresentMon console's output thread so that replaying an ETL gives the
// same rows as `PresentMon --etl_file` (verified against Tests/Gold by test_capture_gold_etl). Adapted from
// PresentMon v2.6.1 (https://github.com/GameTechDev/PresentMon, tag v2.6.1, commit 95d0312a):
//   * PresentMon/OutputThread.cpp: UpdateProcessEvents, ProcessProcessEvent, GetPresentProcessInfo,
//     ProcessEvents (V2 branch), PruneOldSwapChainData, QueryProcessName;
//   * PresentMon/CsvOutput.cpp: the default-CSV column derivation of WriteCsvRow<FrameMetrics>(FrameData)
//     (NA rules, MsBetweenAppStart = MsCPUBusy + MsCPUWait or 0, AnimationTime fallback);
//   * PresentMon/MainThread.cpp: consumer configuration and the 2 s deferral limit set after Start().
// Deliberate differences from the console: no process handles are kept open (real-time names come from a
// caller-supplied lookup, process exit from ETW process events); targets are process ids and may be added while
// running; process events are ordered with a stable sort.
//
// Original work: Copyright (C) 2017-2024 Intel Corporation; Copyright (c) 2025 NVIDIA CORPORATION &
// AFFILIATES. All rights reserved. Licensed under the MIT License:
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"),
//   to deal in the Software without restriction, including without limitation
//   the rights to use, copy, modify, merge, publish, distribute, sublicense,
//   and/or sell copies of the Software, and to permit persons to whom
//   the Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included
//   in all copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
//   OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
//   THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
//   OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
//   ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
//   OR OTHER DEALINGS IN THE SOFTWARE.
#include "pm_session.h"

#include <PresentData/PresentMonTraceConsumer.hpp>
#include <PresentData/PresentMonTraceSession.hpp>
#include <IntelPresentMon/CommonUtilities/Qpc.h>
#include <IntelPresentMon/CommonUtilities/mc/MetricsCalculator.h>
#include <IntelPresentMon/CommonUtilities/mc/MetricsTypes.h>
#include <IntelPresentMon/CommonUtilities/mc/UnifiedSwapChain.h>
#include <IntelPresentMon/CommonUtilities/str/String.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <limits>
#include <mutex>
#include <set>
#include <unordered_map>
#include <utility>

#include "strings.h"

namespace vi::capture::detail {

namespace pm = pmon::util::metrics;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr wchar_t kUnknownProcess[] = L"<unknown>";

struct SwapChainData {
  pm::UnifiedSwapChain unified;
};

struct ProcessInfo {
  std::wstring module_name;
  // Node-based map: UnifiedSwapChain::Enqueue hands out pointers into the element, which must stay valid.
  std::unordered_map<uint64_t, SwapChainData> swap_chains;
  bool is_target = false;
};

bool has_value(double v) { return !pm::IsMissingFrameMetricValue(v); }
double or_zero(double v) { return has_value(v) ? v : 0.0; }
double zero_as_na(double v) { return v == 0.0 ? kNaN : v; }

}  // namespace

struct PmSession::State {
  std::unique_ptr<PMTraceConsumer> consumer;
  PMTraceSession session;
  TRACEHANDLE trace_handle = INVALID_PROCESSTRACE_HANDLE;  // copy for ProcessTrace (thread 1)
  bool realtime = false;
  bool started = false;
  bool all_processes = false;
  int64_t frequency = 0;

  // Session control (QueryEtwStatus vs Stop) is serialised.
  std::mutex control_mu;
  bool stopped = false;
  EtwCounters final_counters;
  double max_fill_pct = 0;

  // Output-side state: touched by pump() only (the single poll thread).
  std::unordered_map<uint32_t, ProcessInfo> processes;
  std::vector<ProcessEvent> pending_process_events;
  std::vector<std::shared_ptr<PresentEvent>> batch;

  mutable std::mutex target_mu;
  std::set<uint32_t> targets;

  mutable std::mutex names_mu;
  std::unordered_map<uint32_t, std::wstring> names;

  bool is_target(uint32_t pid) const {
    if (all_processes) return true;
    std::lock_guard lk(target_mu);
    return targets.contains(pid);
  }
  void remember_name(uint32_t pid, const std::wstring& name) {
    std::lock_guard lk(names_mu);
    names[pid] = name;
  }
};

PmSession::PmSession() : s_(std::make_unique<State>()) {}

PmSession::~PmSession() { stop(); }

uint32_t PmSession::start(const CaptureConfig& c, const std::wstring& session_name) {
  auto& s = *s_;
  if (s.started) return ERROR_ALREADY_INITIALIZED;
  s.consumer = std::make_unique<PMTraceConsumer>(static_cast<uint32_t>(c.ring_size));
  PMTraceConsumer& pc = *s.consumer;
  pc.mTrackDisplay = c.track_display;
  pc.mTrackGPU = c.track_gpu;
  pc.mTrackGPUVideo = c.track_gpu_video;
  pc.mTrackInput = c.track_input;
  pc.mTrackFrameType = c.track_frame_type;
  pc.mTrackAppTiming = c.track_app_timing;
  pc.mTrackPcLatency = c.track_pc_latency;
  pc.mTrackD3D12ShaderCompilation = c.track_pso;
  // Offline backpressure stays enabled (console default): during ETL replay the consumer thread waits for the
  // poll thread instead of overwriting completed presents, so a replay never overflows.
  pc.mDisableOfflineBackpressure = false;
  s.all_processes = c.all_processes;
  if (!c.all_processes) {
    // Consumer-side filter (DWM is always kept by PresentData; the output side drops it unless targeted).
    pc.mFilteredProcessIds = true;
    std::lock_guard lk(s.target_mu);
    for (uint32_t pid : c.target_pids) {
      pc.AddTrackedProcessForFiltering(pid);
      s.targets.insert(pid);
    }
  }

  s.session.mPMConsumer = &pc;
  const std::wstring etl = c.etl_in.wstring();
  ULONG status = ERROR_SUCCESS;
  try {
    status = s.session.Start(c.etl_in.empty() ? nullptr : etl.c_str(), session_name.c_str());
  } catch (...) {
    // PMTraceSession::Start stops what it created on its error returns, but not when an exception (e.g.
    // std::bad_alloc while building the provider filters) leaves it after StartTraceW: a real-time session would
    // outlive this process. Stop() checks its handles, so it is safe whatever Start reached.
    s.session.Stop();
    s.session.mPMConsumer = nullptr;
    s.consumer.reset();
    throw;
  }
  if (status != ERROR_SUCCESS) {
    s.session.mPMConsumer = nullptr;
    s.consumer.reset();
    return status;
  }
  s.realtime = c.etl_in.empty();
  s.frequency = s.session.mTimestampFrequency.QuadPart;
  // MainThread.cpp sets the deferral limit after Start(), once the session's timestamp frequency is known.
  pc.mDeferralTimeLimit = static_cast<uint64_t>(c.deferral_s * static_cast<double>(s.frequency));
  s.trace_handle = s.session.mTraceHandle;
  s.started = true;
  return ERROR_SUCCESS;
}

uint32_t PmSession::process_trace() {
  auto& s = *s_;
  if (!s.started) return ERROR_INVALID_STATE;
  TRACEHANDLE handle = s.trace_handle;
  return ProcessTrace(&handle, 1, nullptr, nullptr);
}

void PmSession::add_target_pid(uint32_t pid) {
  auto& s = *s_;
  {
    std::lock_guard lk(s.target_mu);
    s.targets.insert(pid);
  }
  if (s.consumer) s.consumer->AddTrackedProcessForFiltering(pid);
}

void PmSession::stop() {
  auto& s = *s_;
  std::lock_guard lk(s.control_mu);
  if (!s.started || s.stopped) return;
  if (s.realtime) {
    EtwStatus st{};
    if (s.session.QueryEtwStatus(&st)) s.max_fill_pct = std::max(s.max_fill_pct, st.mEtwBufferFillPct);
  }
  // Real-time: providers disabled, session queried (lost counters) and stopped, trace closed -> ProcessTrace
  // returns after the buffers it holds. ETL: trace closed and buffer processing cancelled.
  s.session.Stop();
  if (s.realtime) {
    s.final_counters.queried = true;
    s.final_counters.events_lost = s.session.mNumEventsLost;
    s.final_counters.buffers_lost = s.session.mNumBuffersLost;
    s.final_counters.buffer_fill_pct = s.max_fill_pct;
  }
  s.stopped = true;
}

EtwCounters PmSession::query_etw() {
  auto& s = *s_;
  std::lock_guard lk(s.control_mu);
  if (s.stopped) return s.final_counters;
  if (!s.started || !s.realtime) return {};
  EtwStatus st{};
  if (!s.session.QueryEtwStatus(&st)) return {};
  s.max_fill_pct = std::max(s.max_fill_pct, st.mEtwBufferFillPct);
  return {true, st.mEtwEventsLost, st.mEtwBuffersLost, s.max_fill_pct};
}

// PresentData keeps a completed present out of the dequeue list while one of three flags is set
// (PresentMonTraceConsumer.cpp:2536-2558 UpdateReadyCount), and the list is dequeued strictly in completion order, so
// such a present also holds every present completed after it:
//   * WaitingForFlipFrameType (CompletePresent, :2218-2221): cleared by the next MMIOFlipMultiPlaneOverlay3_Info v8
//     event of the same (VidPnSourceId, LayerIndex) (:1417-1466). A DWM present on a monitor that stops changing
//     waits for a flip that never comes (measured on this machine: three displays attached).
//   * WaitingForFrameId (ApplyPresentFrameType, :3565-3577, for every present preceded by an Intel-PresentMon
//     PresentFrameType event, e.g. refrender's markers): cleared only when a LATER present of the same process
//     completes (:2357-2408). The last present of a process waits forever.
//   * WaitingForPresentStop (:2210-2212): cleared by the DXGI/D3D9 Present_Stop event (:2776-2782).
// The only other release is the stale-deferral rule (:2455-2467): when a present completes whose PresentStartTime is
// more than mDeferralTimeLimit after the oldest held one, that one is released (WaitingForPresentStop -> IsLost,
// WaitingForFlipFrameType cleared). Time therefore advances only through later present completions; at the end of a
// trace there are none. After ProcessTrace has returned the consumer state is final and no event can arrive, so the
// deferral of every held present has expired by definition: release them with the same rule (and clear
// WaitingForFrameId, whose purpose - propagating XeSS-FG app data to a LATER present with the same FrameId - has no
// later present to serve). Incomplete presents (still in mTrackedPresents) stay where they are.
PmSession::EndOfTrace PmSession::release_deferred_at_end() {
  auto& s = *s_;
  EndOfTrace r;
  if (!s.started || !s.consumer || !s.realtime) return r;
  PMTraceConsumer& pc = *s.consumer;
  {
    std::lock_guard lk(pc.mPresentEventMutex);
    for (uint32_t i = pc.mReadyCount; i < pc.mCompletedCount; ++i) {
      const std::shared_ptr<PresentEvent>& p = pc.mCompletedPresents[pc.GetRingIndex(pc.mCompletedIndex + i)];
      if (!p) continue;
      if (s.is_target(p->ProcessId)) ++r.released;
      if (p->WaitingForPresentStop) {
        p->WaitingForPresentStop = false;
        p->IsLost = true;
      }
      p->WaitingForFlipFrameType = false;
      p->WaitingForFrameId = false;
    }
    pc.mReadyCount = pc.mCompletedCount;
  }
  for (const std::shared_ptr<PresentEvent>& p : pc.mTrackedPresents) {
    if (p && !p->IsCompleted && s.is_target(p->ProcessId)) ++r.incomplete;
  }
  return r;
}

uint64_t PmSession::overflowed_presents() const {
  return s_->consumer ? s_->consumer->GetNumOverflowedPresents() : 0;
}

std::unordered_map<uint32_t, std::string> PmSession::process_names() const {
  std::unordered_map<uint32_t, std::string> out;
  std::lock_guard lk(s_->names_mu);
  for (const auto& [pid, name] : s_->names) out.emplace(pid, pmon::util::str::ToNarrow(name));
  return out;
}

int64_t PmSession::qpc_frequency() const { return s_->frequency; }

int64_t PmSession::start_qpc() const {
  // Written by the consumer thread at the first ETL event (PMTraceSession EventRecordCallback). Callers read it
  // after a non-empty dequeue, which synchronises through PMTraceConsumer::mPresentEventMutex.
  return s_->session.mStartTimestamp.QuadPart;
}

namespace {

// ProcessProcessEvent (OutputThread.cpp:164): a start event (re)names the process and keeps its swap chains;
// a stop event forgets the process.
void handle_process_event(PmSession::State& s, const ProcessEvent& e) {
  if (e.IsStartEvent) {
    auto& info = s.processes.try_emplace(e.ProcessId).first->second;
    info.module_name = e.ImageFileName;
    info.is_target = s.is_target(e.ProcessId);
    s.remember_name(e.ProcessId, e.ImageFileName);
  } else {
    s.processes.erase(e.ProcessId);
  }
}

// GetPresentProcessInfo (OutputThread.cpp:321). Returns true when the present must be skipped (non-target
// process, or the first present of a swap chain, which only seeds its history). With create == false and an
// unknown process, returns false with *out_info == nullptr and *out_time = the present's start time.
bool get_present_process_info(PmSession::State& s, const std::shared_ptr<PresentEvent>& p, bool create,
                              const NameLookup& lookup, ProcessInfo** out_info, SwapChainData** out_chain,
                              uint64_t* out_time) {
  ProcessInfo* info = nullptr;
  if (auto it = s.processes.find(p->ProcessId); it != s.processes.end()) {
    info = &it->second;
  } else {
    if (!create) {
      *out_info = nullptr;
      *out_chain = nullptr;
      *out_time = p->PresentStartTime;
      return false;
    }
    ProcessInfo fresh;
    // QueryProcessName: ETL replay has no live process to ask.
    if (s.realtime && lookup) fresh.module_name = lookup(p->ProcessId);
    if (fresh.module_name.empty()) fresh.module_name = kUnknownProcess;
    fresh.is_target = s.is_target(p->ProcessId);
    s.remember_name(p->ProcessId, fresh.module_name);
    info = &s.processes.emplace(p->ProcessId, std::move(fresh)).first->second;
  }

  if (!info->is_target) {
    // Targets can be added while running (add_target_pid); the console fixes them at process discovery.
    if (!s.is_target(p->ProcessId)) return true;
    info->is_target = true;
  }

  SwapChainData& chain = info->swap_chains[p->SwapChainAddress];
  if (!chain.unified.swapChain.lastPresent.has_value()) {
    chain.unified.SeedFromFirstPresent(pm::FrameData::CopyFrameData(p));
    return true;
  }
  *out_info = info;
  *out_chain = &chain;
  *out_time = chain.unified.GetLastPresentQpc();
  return false;
}

// One CSV row of the console (CsvOutput.cpp:1122 WriteCsvRow<FrameMetrics>(FrameData), default metrics with
// --qpc_time) as a FrameRecord, plus the extra fields.
FrameRecord make_record(const ProcessInfo& info, const pm::FrameData& f, const pm::FrameMetrics& m, bool is_app) {
  FrameRecord r;
  r.application = pmon::util::str::ToNarrow(info.module_name);
  r.process_id = f.processId;
  r.swap_chain_address = f.swapChainAddress;
  r.present_runtime = runtime_text(f.runtime);
  r.sync_interval = f.syncInterval;
  r.present_flags = f.presentFlags;
  r.allows_tearing = f.supportsTearing;
  r.present_mode = present_mode_text(f.presentMode);
  r.frame_type = frame_type_text(m.frameType);
  r.time_in_qpc = m.timeInSeconds;  // a QPC value despite the upstream member name
  r.ms_between_simulation_start = has_value(m.msBetweenSimStarts) ? m.msBetweenSimStarts : kNaN;
  r.ms_between_presents = m.msBetweenPresents;
  r.ms_between_display_change = zero_as_na(m.msBetweenDisplayChange);
  r.ms_in_present_api = m.msInPresentApi;
  r.ms_render_present_latency = m.msUntilRenderComplete;
  r.ms_until_displayed = zero_as_na(m.msUntilDisplayed);
  r.ms_pc_latency = has_value(m.msPcLatency) ? m.msPcLatency : kNaN;
  r.cpu_start_qpc = m.cpuStartQpc;
  r.ms_between_app_start = or_zero(m.msCPUBusy + m.msCPUWait);
  r.ms_cpu_busy = or_zero(m.msCPUBusy);
  r.ms_cpu_wait = or_zero(m.msCPUWait);
  r.ms_gpu_latency = m.msGPULatency;
  r.ms_gpu_time = m.msGPUBusy + m.msGPUWait;
  r.ms_gpu_busy = m.msGPUBusy;
  r.ms_gpu_wait = m.msGPUWait;
  r.ms_video_busy = m.msVideoBusy;
  r.ms_animation_error = has_value(m.msAnimationError) ? m.msAnimationError : kNaN;
  if (has_value(m.msAnimationTime)) {
    r.animation_time = m.msAnimationTime;
  } else if (m.msDisplayedTime == 0.0 ||
             (m.frameType != FrameType::Application && m.frameType != FrameType::NotSet)) {
    r.animation_time = kNaN;
  } else {
    r.animation_time = 0.0;
  }
  r.ms_flip_delay = has_value(m.msFlipDelay) ? m.msFlipDelay : kNaN;
  r.ms_all_input_to_photon_latency = has_value(m.msAllInputPhotonLatency) ? m.msAllInputPhotonLatency : kNaN;
  r.ms_click_to_photon_latency = has_value(m.msClickToPhotonLatency) ? m.msClickToPhotonLatency : kNaN;
  r.ms_instrumented_latency = has_value(m.msInstrumentedLatency) ? m.msInstrumentedLatency : kNaN;

  r.frame_id = f.frameId;
  r.app_frame_id = f.appFrameId;
  r.displayed = !m.isDroppedFrame;
  r.dropped = f.finalState != PresentResult::Presented;
  r.is_app_frame = is_app;
  r.screen_qpc = m.screenTimeQpc;
  r.present_start_qpc = m.presentStartQpc;
  r.pso_compile_count = m.psoCompileCount;
  r.ms_display_latency = m.isDroppedFrame ? kNaN : m.msDisplayLatency;
  r.ms_displayed_time = m.isDroppedFrame ? kNaN : m.msDisplayedTime;
  return r;
}

bool is_dwm(const std::wstring& name) {
  std::wstring lower = name;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
  return lower.find(L"dwm.exe") != std::wstring::npos;
}

// PruneOldSwapChainData (OutputThread.cpp:247): real-time only; forget swap chains idle for 4 s (DWM's 0x0
// chain excepted).
void prune_old_swap_chains(PmSession::State& s, uint64_t latest_qpc) {
  if (!s.realtime || latest_qpc == 0) return;
  const uint64_t window = s.session.MilliSecondsDeltaToTimestamp(4000.0);
  if (latest_qpc <= window) return;
  const uint64_t min_qpc = latest_qpc - window;
  for (auto& [pid, info] : s.processes) {
    const bool dwm = is_dwm(info.module_name);
    for (auto it = info.swap_chains.begin(); it != info.swap_chains.end();) {
      const bool keep = (dwm && it->first == 0) || !it->second.unified.IsPrunableBefore(min_qpc);
      it = keep ? std::next(it) : info.swap_chains.erase(it);
    }
  }
}

}  // namespace

size_t PmSession::pump(std::vector<FrameRecord>& out, const NameLookup& lookup, SeenStarts* seen) {
  auto& s = *s_;
  if (!s.started || !s.consumer) return 0;
  PMTraceConsumer& pc = *s.consumer;

  // UpdateProcessEvents (OutputThread.cpp:192). DequeueProcessEvents swaps vectors: hand it an empty one.
  {
    std::vector<ProcessEvent> fresh;
    pc.DequeueProcessEvents(fresh);
    if (!fresh.empty()) {
      s.pending_process_events.insert(s.pending_process_events.end(), std::make_move_iterator(fresh.begin()),
                                      std::make_move_iterator(fresh.end()));
      std::stable_sort(s.pending_process_events.begin(), s.pending_process_events.end(),
                       [](const ProcessEvent& a, const ProcessEvent& b) { return a.QpcTime < b.QpcTime; });
    }
  }

  s.batch.clear();
  pc.DequeuePresentEvents(s.batch);
  if (s.batch.empty()) return 0;

  // ProcessEvents (OutputThread.cpp:407), V2 metrics branch.
  const size_t before = out.size();
  const pmon::util::QpcConverter qpc(static_cast<uint64_t>(s.frequency),
                                     static_cast<uint64_t>(s.session.mStartTimestamp.QuadPart));
  auto& events = s.pending_process_events;
  const size_t event_count = events.size();
  size_t event_index = 0;
  bool check_process_time = event_count > 0;
  uint64_t present_time = 0;

  for (const auto& present : s.batch) {
    if (!present) continue;
    if (seen != nullptr && s.is_target(present->ProcessId)) {
      // Dequeued = PresentData is done with it (lost and failed presents included): drain bookkeeping.
      auto& v = (*seen)[{present->ProcessId, present->SwapChainAddress}];
      v = std::max<uint64_t>(v, present->PresentStartTime);
    }
    if (present->IsLost || present->PresentFailed) continue;

    ProcessInfo* info = nullptr;
    SwapChainData* chain = nullptr;
    if (get_present_process_info(s, present, false, lookup, &info, &chain, &present_time)) continue;

    // Process events that happened before this present (a termination of this very process waits).
    if (check_process_time) {
      while (events[event_index].QpcTime < present_time) {
        const ProcessEvent& e = events[event_index];
        if (!e.IsStartEvent && e.ProcessId == present->ProcessId) break;
        handle_process_event(s, e);
        if (++event_index == event_count) {
          check_process_time = false;
          break;
        }
      }
    }

    if (info == nullptr && get_present_process_info(s, present, true, lookup, &info, &chain, &present_time)) continue;

    auto ready = chain->unified.Enqueue(pm::FrameData::CopyFrameData(present), pm::MetricsVersion::V2);
    for (auto& item : ready) {
      pm::FrameData& frame = item.presentPtr != nullptr ? *item.presentPtr : item.present;
      pm::FrameData* next = item.nextDisplayedPtr;
      // Which display instance is the application's own frame (MetricsCalculator.cpp: isAppFrame =
      // displayIndex == appIndex); ComputeMetricsForPresent emits one row per index from startIndex on.
      const pm::DisplayIndexing indexing = pm::DisplayIndexing::Calculate(frame, next);
      auto computed = pm::ComputeMetricsForPresent(qpc, frame, next, chain->unified.swapChain, pm::MetricsVersion::V2);
      for (size_t k = 0; k < computed.size(); ++k) {
        const bool is_app = indexing.startIndex + k == indexing.appIndex;
        out.push_back(make_record(*info, frame, computed[k].metrics, is_app));
      }
    }
  }

  prune_old_swap_chains(s, present_time);
  if (event_index > 0) {
    events.erase(events.begin(), events.begin() + static_cast<std::ptrdiff_t>(event_index));
  }
  s.batch.clear();
  return out.size() - before;
}

}  // namespace vi::capture::detail
