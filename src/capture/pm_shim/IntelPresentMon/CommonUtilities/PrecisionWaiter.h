#pragma once
// studious-palm-tree shim for PresentMon's IntelPresentMon/CommonUtilities/PrecisionWaiter.h (original code,
// written for this project). Overlaid into <build>/pm_subset by src/capture/cmake/ViPresentData.cmake.
//
// PMTraceSession owns a PrecisionWaiter (PresentMonTraceSession.hpp:34) that is used only when ETL replay is
// paced to real time (PMTraceConsumer::mPaceEvents / mRetimeEvents). vi_capture never enables pacing, so the
// shim is a trivial sleeping waiter with upstream's constructor/Wait signature and no waitable-timer handle.
#include <chrono>
#include <thread>

// Upstream's header includes Qpc.h, and PresentMonTraceSession.cpp relies on that transitively
// (pmon::util::GetCurrentTimestamp). Inside the staged tree Qpc.h sits next to this file.
#if __has_include("Qpc.h")
#include "Qpc.h"
#endif

namespace pmon::util {

class PrecisionWaiter {
 public:
  static constexpr double standardWaitBuffer = 0.001;

  explicit PrecisionWaiter(double defaultWaitBuffer = standardWaitBuffer) noexcept : buffer_(defaultWaitBuffer) {}
  PrecisionWaiter(const PrecisionWaiter&) = delete;
  PrecisionWaiter& operator=(const PrecisionWaiter&) = delete;

  // Sleeps for about `seconds` (no spin phase); returns 0 like an on-time upstream wait.
  double Wait(double seconds, bool /*alertable*/ = false) noexcept {
    if (seconds > 0.0) {
      try {
        std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
      } catch (...) {
      }
    }
    return 0.0;
  }
  double WaitUnbuffered(double seconds, bool alertable = false) noexcept { return Wait(seconds, alertable); }
  double WaitWithBuffer(double seconds, double /*buffer*/, bool alertable = false) noexcept {
    return Wait(seconds, alertable);
  }
  double DefaultWaitBuffer() const noexcept { return buffer_; }

 private:
  double buffer_;
};

}  // namespace pmon::util
