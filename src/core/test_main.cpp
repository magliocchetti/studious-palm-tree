#include <cstring>
#include <exception>

#include "vi/core/test.h"
#include "vi/core/timer.h"

namespace vi::test {

std::vector<Case>& registry() {
  static std::vector<Case> r;
  return r;
}

int& current_failures() {
  static int n = 0;
  return n;
}

void report_failure(const char* file, int line, const std::string& msg) {
  ++current_failures();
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
    current_failures() = 0;
    vi::Stopwatch sw;
    std::string status;
    try {
      c.fn();
      status = current_failures() ? "FAIL" : "ok";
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
  return failed ? 1 : 0;
}
