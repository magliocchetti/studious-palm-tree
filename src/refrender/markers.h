#pragma once
// Intel-PresentMon application markers (ETW provider "Intel-PresentMon", PresentMonProvider.h of the promoted
// PresentMon v2.6.1, MIT). Compiled in when the build defines VI_REFRENDER_HAVE_PM_PROVIDER (vi_pm_provider object
// library); otherwise every call is a no-op and compiled() is false.
//
// Per frame (frameId = frame_id): Application_SimulationStart/End, RenderSubmitStart/End, PresentStart/End and,
// right before Present on the presenting thread, PresentFrameType(frame_id, FrameType_Original) - application
// frames only. Events cost nothing unless an ETW session enables the provider.
#include <cstdint>

#include "vi/core/json.h"
#include "vi/refrender/feature.h"

namespace vi::refrender::detail {

class PmMarkers {
 public:
  explicit PmMarkers(bool enable);
  ~PmMarkers();
  PmMarkers(const PmMarkers&) = delete;
  PmMarkers& operator=(const PmMarkers&) = delete;

  static bool compiled();
  bool active() const { return ctx_ != nullptr; }

  void app(LatencyMarker m, uint32_t frame_id);
  void present_frame_type_original(uint32_t frame_id);

  vi::json::Value describe() const;

 private:
  void count_event(unsigned long status);  // one event written; status = the provider's ULONG result

  void* ctx_ = nullptr;  // PresentMonProvider*
  bool enabled_ = false;
  uint64_t events_ = 0;
  uint64_t write_failures_ = 0;
  unsigned long last_failure_ = 0;
};

}  // namespace vi::refrender::detail
