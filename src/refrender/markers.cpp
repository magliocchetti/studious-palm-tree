#include "markers.h"

#include <windows.h>

#include <cstdint>

#ifdef VI_REFRENDER_HAVE_PM_PROVIDER
// PresentMonProvider.h uses uint32_t/uint64_t without including <stdint.h> itself (<cstdint> above provides them).
#include "PresentMonProvider.h"
#endif

namespace vi::refrender::detail {

#ifdef VI_REFRENDER_HAVE_PM_PROVIDER
namespace {
PresentMonProvider* pm(void* p) { return static_cast<PresentMonProvider*>(p); }
}  // namespace
#endif

bool PmMarkers::compiled() {
#ifdef VI_REFRENDER_HAVE_PM_PROVIDER
  return true;
#else
  return false;
#endif
}

PmMarkers::PmMarkers(bool enable) : enabled_(enable) {
#ifdef VI_REFRENDER_HAVE_PM_PROVIDER
  if (enable) ctx_ = PresentMonProvider_Initialize();  // nullptr when EventRegister fails
#endif
}

PmMarkers::~PmMarkers() {
#ifdef VI_REFRENDER_HAVE_PM_PROVIDER
  if (ctx_) PresentMonProvider_ShutDown(pm(ctx_));
#endif
}

void PmMarkers::app(LatencyMarker m, uint32_t frame_id) {
#ifdef VI_REFRENDER_HAVE_PM_PROVIDER
  if (!ctx_) return;
  ULONG st = ERROR_SUCCESS;
  switch (m) {
    case LatencyMarker::SimulationStart: st = PresentMonProvider_Application_SimulationStart(pm(ctx_), frame_id); break;
    case LatencyMarker::SimulationEnd: st = PresentMonProvider_Application_SimulationEnd(pm(ctx_), frame_id); break;
    case LatencyMarker::RenderSubmitStart:
      st = PresentMonProvider_Application_RenderSubmitStart(pm(ctx_), frame_id);
      break;
    case LatencyMarker::RenderSubmitEnd:
      st = PresentMonProvider_Application_RenderSubmitEnd(pm(ctx_), frame_id);
      break;
    case LatencyMarker::PresentStart: st = PresentMonProvider_Application_PresentStart(pm(ctx_), frame_id); break;
    case LatencyMarker::PresentEnd: st = PresentMonProvider_Application_PresentEnd(pm(ctx_), frame_id); break;
  }
  ++events_;
  if (st != ERROR_SUCCESS) {
    ++write_failures_;
    last_failure_ = st;
  }
#else
  (void)m;
  (void)frame_id;
#endif
}

void PmMarkers::present_frame_type_original(uint32_t frame_id) {
#ifdef VI_REFRENDER_HAVE_PM_PROVIDER
  if (!ctx_) return;
  const ULONG st = PresentMonProvider_PresentFrameType(pm(ctx_), frame_id, PresentMonProvider_FrameType_Original);
  ++events_;
  if (st != ERROR_SUCCESS) {
    ++write_failures_;
    last_failure_ = st;
  }
#else
  (void)frame_id;
#endif
}

vi::json::Value PmMarkers::describe() const {
  vi::json::Value d = vi::json::Value::object();
  d["compiled"] = compiled();
  d["enabled"] = enabled_;
  d["initialized"] = ctx_ != nullptr;
  d["provider"] = "Intel-PresentMon";
  d["events_written"] = events_;
  d["write_failures"] = write_failures_;
  if (write_failures_) d["last_failure_win32"] = static_cast<uint64_t>(last_failure_);
  return d;
}

}  // namespace vi::refrender::detail
