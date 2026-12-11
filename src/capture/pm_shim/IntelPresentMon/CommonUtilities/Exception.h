#pragma once
// studious-palm-tree shim for PresentMon's IntelPresentMon/CommonUtilities/Exception.h (original code, written for this
// project). Overlaid into <build>/pm_subset by src/capture/cmake/ViPresentData.cmake.
//
// Upstream's header pulls in the PresentMon service API (PresentMonAPI2/PresentMonAPI.h, PM_STATUS) and a
// stack-trace facility. The vendored subset only needs:
//   * pmon::util::Exception constructible from a message, and PM_DEFINE_EX(Name) deriving from it
//     (PresentData/TraceLogging.h:17);
//   * Except<E>(args...) returning a throwable E (TraceLogging.h / TraceLogging.cpp);
//   * ReportException() producing a loggable description of the in-flight exception
//     (PresentMonTraceConsumer.cpp, inside catch (...)).
// Header-only; no link dependency.
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "str/String.h"

namespace pmon::util {

class Exception : public std::exception {
 public:
  Exception() noexcept = default;
  explicit Exception(std::string message) noexcept : note_(std::move(message)) {}
  const char* what() const noexcept override { return note_.c_str(); }
  const std::string& GetNote() const noexcept { return note_; }

 private:
  std::string note_;
};

// Upstream captures a stack trace here; the shim only constructs the exception.
template <class E = Exception, class... R>
E Except(R&&... args) {
  return E{std::forward<R>(args)...};
}

// Description of the exception currently being handled (call from inside a catch block), or of `ex`.
inline std::string ReportException(std::string note = {}, std::exception_ptr ex = {}) noexcept {
  try {
    if (!ex) ex = std::current_exception();
    std::string what = "unknown exception";
    if (ex) {
      try {
        std::rethrow_exception(ex);
      } catch (const std::exception& e) {
        what = e.what();
      } catch (...) {
        what = "non-std exception";
      }
    } else {
      what = "no exception in flight";
    }
    return note.empty() ? what : note + ": " + what;
  } catch (...) {
    return {};
  }
}

}  // namespace pmon::util

#define PM_DEFINE_EX_FROM(base, name) \
  class name : public base {          \
   public:                            \
    using base::base;                 \
  }
#define PM_DEFINE_EX(name)                          \
  class name : public ::pmon::util::Exception {     \
   public:                                          \
    using Exception::Exception;                     \
  }

// Prevents any exception from leaking out of a statement.
#define pmquell(stat) \
  try {               \
    stat;             \
  } catch (...) {     \
  }
