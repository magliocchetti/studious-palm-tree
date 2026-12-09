#include <atomic>
#include <cstring>
#include <exception>
#include <mutex>

#include "vi/core/test.h"
#include "vi/core/timer.h"

namespace vi::test {

std::vector<Case>& registry() {
  static std::vector<Case> r;
  return r;
}

// Thread-safe: VI_CHECK may be used from worker threads (job-system / concurrency tests).
// VI_REQUIRE must still only throw on the test's own thread (an exception escaping a std::thread
// terminates the process).
static std::atomic<int> g_failures{0};
static std::mutex g_report_mutex;

int current_failures_value() { return g_failures.load(std::memory_order_acquire); }
void reset_failures() { g_failures.store(0, std::memory_order_release); }

void report_failure(const char* file, int line, const std::string& msg) {
  g_failures.fetch_add(1, std::memory_order_acq_rel);
  std::lock_guard lock(g_report_mutex);
  std::fprintf(stderr, "    FAIL %s(%d): %s\n", file, line, msg.c_str());
}

}  // namespace vi::test

int main(int argc, char** argv) {
  using namespace vi::test;
  const char* filter = nullptr;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--list") == 0) {
      for (const auto& c : registry()) std::printf("%s\n", c.name);
      return 0;
    }
    filter = argv[i];
  }
  int passed = 0, failed = 0, skipped = 0;
  for (const auto& c : registry()) {
    if (filter && !std::strstr(c.name, filter)) continue;
    reset_failures();
    vi::Stopwatch sw;
    std::string status;
    try {
      c.fn();
      status = current_failures_value() ? "FAIL" : "ok";
    } catch (const Skip& s) {
      status = "SKIP (" + s.reason + ")";
      ++skipped;
      std::printf("[ %-4s ] %s  %s\n", "SKIP", c.name, s.reason.c_str());
      continue;
    } catch (const Failure&) {
      status = "FAIL";
    } catch (const std::exception& e) {
      report_failure(c.file, c.line, std::string("unhandled exception: ") + e.what());
      status = "FAIL";
    } catch (...) {
      report_failure(c.file, c.line, "unhandled non-std exception");
      status = "FAIL";
    }
    if (status == "ok") ++passed; else ++failed;
    std::printf("[ %-4s ] %s  (%.2f ms)\n", status.c_str(), c.name, sw.elapsed_ms());
  }
  std::printf("== %d passed, %d failed, %d skipped\n", passed, failed, skipped);
  if (failed) return 1;
  // Every selected case skipped (e.g. no GPU / no desktop): report "skipped" to CTest
  // (vi_add_test sets SKIP_RETURN_CODE 77) instead of a vacuous pass.
  if (passed == 0 && skipped > 0) return 77;
  return 0;
}
