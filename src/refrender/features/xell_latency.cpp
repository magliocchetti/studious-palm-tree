// ILatencyHook "xell" (xell=on): Intel XeLL 1.3 latency reduction (xell_developer_guide_english.md).
//
// init() creates the context (xellD3D12CreateContext, xell_d3d12.h:28) before the swap chain exists, waits for the GPU
// to go idle (the guide's checklist requires it before xellSetSleepMode) and enables low-latency mode
// (xellSetSleepMode, xell.h:161). The core then calls xellSleep (xell.h:177) once per frame before the simulation and
// delivers all six markers (xellAddMarkerData, xell.h:186) with the core frame id, which is also XeSS-FG's present id
// (xess_fg_developer_guide_english.md, "Connect with XeLL": both must use the same value). poll() reads the last 64
// frame reports (xellGetFramesReports, xell.h:236) into the xell_* columns of the matching records. shutdown()
// (xellDestroyContext, xell.h:153) runs after the present path's, so XeLL outlives XeSS-FG as both guides require.
//
// frame_cap_hz is applied through XeLL, not by the core: with low-latency mode on, the guide's checklist requires
// "FPS Cap is controlled via xellSetSleepMode API when Low Latency mode is active" and any internal limiter to be off
// ("Frame Limiter"). init() sets minimumIntervalUs = round(1e6 / frame_cap_hz) (guide "Enable Features": "use this
// parameter to force a desired frame limit by passing the time in us"; xell.h:88-91 "If != 0 it will enable fps
// capping") and limits_frame_rate() tells the core to skip its own cap.
// Headless runs have no Present: the core still delivers PRESENT_START/END where a windowed run presents (renderer.cpp
// frame()), so every frame carries all six markers; XeLL's VSync alignment does not apply without a flip-model swap
// chain (guide "Behavior", "Requirements"), its render-queue reduction does.
#if defined(VI_REFRENDER_HAVE_XESS)

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "vi/core/log.h"
#include "vi/gpu/device.h"
#include "vi/refrender/feature.h"
#include "vi/refrender/report_attribution.h"
#include "xess_sdk.h"

// After d3d12.h (vi/refrender/feature.h): the SDK headers' own includes are then no-ops.
#include <xell/xell.h>
#include <xell/xell_d3d12.h>

namespace vi::refrender {
namespace {

using vi::json::Value;
using xess_sdk::check;

constexpr const wchar_t* kDll = L"libxell.dll";
constexpr size_t kReports = 64;  // xellGetFramesReports fills "Last 64 frames reports" (xell.h:233)

xell_latency_marker_type_t to_xell(LatencyMarker m) {
  switch (m) {
    case LatencyMarker::SimulationStart: return XELL_SIMULATION_START;
    case LatencyMarker::SimulationEnd: return XELL_SIMULATION_END;
    case LatencyMarker::RenderSubmitStart: return XELL_RENDERSUBMIT_START;
    case LatencyMarker::RenderSubmitEnd: return XELL_RENDERSUBMIT_END;
    case LatencyMarker::PresentStart: return XELL_PRESENT_START;
    case LatencyMarker::PresentEnd: return XELL_PRESENT_END;
  }
  return XELL_MARKER_COUNT;
}

void log_cb(const char* message, xell_logging_level_t level) {
  if (level >= XELL_LOGGING_LEVEL_WARNING) VI_WARN("XeLL: %s", message ? message : "");
}

bool empty_report(const xell_frame_report_t& r) {
  return r.m_sim_start_ts == 0 && r.m_sim_end_ts == 0 && r.m_render_submit_start_ts == 0 &&
         r.m_render_submit_end_ts == 0 && r.m_present_start_ts == 0 && r.m_present_end_ts == 0;
}

class XellHook final : public ILatencyHook {
 public:
  void init(RenderServices& rs) override {
    lib_.emplace(kDll);
    get_version_ = lib_->get<decltype(&xellGetVersion)>("xellGetVersion");
    create_ = lib_->get<decltype(&xellD3D12CreateContext)>("xellD3D12CreateContext");
    destroy_ = lib_->get<decltype(&xellDestroyContext)>("xellDestroyContext");
    set_log_ = lib_->get<decltype(&xellSetLoggingCallback)>("xellSetLoggingCallback");
    set_sleep_mode_ = lib_->get<decltype(&xellSetSleepMode)>("xellSetSleepMode");
    get_sleep_mode_ = lib_->get<decltype(&xellGetSleepMode)>("xellGetSleepMode");
    sleep_ = lib_->get<decltype(&xellSleep)>("xellSleep");
    add_marker_ = lib_->get<decltype(&xellAddMarkerData)>("xellAddMarkerData");
    reports_fn_ = lib_->get<decltype(&xellGetFramesReports)>("xellGetFramesReports");

    xell_version_t v{};
    check(get_version_(&v), "xellGetVersion");
    version_ = xess_sdk::version_string(v);
    xess_sdk::check_create(create_(rs.device().d3d(), &ctx_), "xellD3D12CreateContext");
    set_log_(ctx_, XELL_LOGGING_LEVEL_WARNING, &log_cb);
    rs.device().queue().flush();
    xell_sleep_params_t p{};
    const int64_t cap_hz = rs.settings().integer("frame_cap_hz");  // [0, 240] (settings.cpp); 0 = no cap
    p.minimumIntervalUs = cap_hz > 0 ? static_cast<uint32_t>(std::llround(1.0e6 / static_cast<double>(cap_hz))) : 0;
    p.bLowLatencyMode = 1;
    check(set_sleep_mode_(ctx_, &p), "xellSetSleepMode");
    check(get_sleep_mode_(ctx_, &mode_), "xellGetSleepMode");
  }

  void sleep(uint32_t frame_id) override {
    check(sleep_(ctx_, frame_id), "xellSleep");
    if (!first_id_) first_id_ = frame_id;
    last_id_ = frame_id;
  }

  void marker(LatencyMarker m, uint32_t frame_id) override {
    check(add_marker_(ctx_, frame_id, to_xell(m)), "xellAddMarkerData");
  }

  // xellGetFramesReports is a debugging aid and libxell sometimes labels a report with another frame's id
  // (vi/refrender/report_attribution.h): attributed blindly, such a report overwrites one frame's xell_* columns with
  // another frame's times and leaves that frame without a report. Only plausible reports are attributed; the others
  // are counted once each (report_order_violations). A report contradicting an earlier attribution of its id is not
  // applied (report_conflicts): the first attribution stands, later polls repeat a report unchanged.
  void poll(FrameRecordView records) override {
    check(reports_fn_(ctx_, reports_.data()), "xellGetFramesReports");
    ++polls_;
    std::vector<const xell_frame_report_t*> present;
    std::vector<ReportStamp> stamps;
    for (const xell_frame_report_t& r : reports_) {
      if (empty_report(r)) continue;
      present.push_back(&r);
      stamps.push_back({r.m_frame_id, r.m_sim_start_ts});
    }
    const std::vector<bool> keep = plausible_reports(stamps);
    for (size_t i = 0; i < present.size(); ++i) {
      const xell_frame_report_t& r = *present[i];
      if (!keep[i]) {
        if (rejected_.insert({r.m_frame_id, r.m_sim_start_ts}).second) ++order_violations_;
        continue;
      }
      if (!first_id_ || r.m_frame_id < *first_id_ || r.m_frame_id > last_id_) ++unknown_ids_;
      FrameRecord* rec = records.find(r.m_frame_id);
      if (!rec) continue;
      const XellTimes t{r.m_frame_id,          r.m_sim_start_ts,     r.m_sim_end_ts, r.m_render_submit_start_ts,
                        r.m_render_submit_end_ts, r.m_present_start_ts, r.m_present_end_ts};
      if (rec->xell) {
        if (rec->xell->sim_start_ns != t.sim_start_ns && conflicts_.insert({r.m_frame_id, r.m_sim_start_ts}).second)
          ++conflicts_n_;
        continue;
      }
      ++frames_reported_;
      rec->xell = t;
    }
  }

  void* native_handle() const override { return ctx_; }
  bool limits_frame_rate() const override { return mode_.minimumIntervalUs != 0; }

  void shutdown() override {
    if (ctx_) check(destroy_(std::exchange(ctx_, nullptr)), "xellDestroyContext");
  }

  Value describe() const override {
    Value d = Value::object();
    d["version"] = version_;
    d["low_latency_mode"] = mode_.bLowLatencyMode != 0;
    d["minimum_interval_us"] = mode_.minimumIntervalUs;
    d["polls"] = polls_;
    d["frames_reported"] = frames_reported_;
    d["report_ids_unknown"] = unknown_ids_;
    d["report_order_violations"] = order_violations_;
    d["report_conflicts"] = conflicts_n_;
    return d;
  }

 private:
  std::optional<xess_sdk::Library> lib_;
  decltype(&xellGetVersion) get_version_ = nullptr;
  decltype(&xellD3D12CreateContext) create_ = nullptr;
  decltype(&xellDestroyContext) destroy_ = nullptr;
  decltype(&xellSetLoggingCallback) set_log_ = nullptr;
  decltype(&xellSetSleepMode) set_sleep_mode_ = nullptr;
  decltype(&xellGetSleepMode) get_sleep_mode_ = nullptr;
  decltype(&xellSleep) sleep_ = nullptr;
  decltype(&xellAddMarkerData) add_marker_ = nullptr;
  decltype(&xellGetFramesReports) reports_fn_ = nullptr;

  xell_context_handle_t ctx_ = nullptr;
  std::string version_;
  xell_sleep_params_t mode_{};
  std::array<xell_frame_report_t, kReports> reports_{};
  std::optional<uint32_t> first_id_;
  uint32_t last_id_ = 0;
  uint64_t polls_ = 0, frames_reported_ = 0, unknown_ids_ = 0, order_violations_ = 0, conflicts_n_ = 0;
  std::set<std::pair<uint32_t, uint64_t>> rejected_, conflicts_;  // (frame id, sim start) of each report, counted once
};

const Registrar kRegistrar(FeatureKind::LatencyHook, "xell", [] { return std::make_unique<XellHook>(); },
                           FeatureTraits{.setting_value = "on",
                                         .probe = [] { return xess_sdk::dll_next_to_exe(kDll); },
                                         .description = "Intel XeLL (libxell.dll), low-latency mode"});

}  // namespace
}  // namespace vi::refrender

#endif  // VI_REFRENDER_HAVE_XESS
