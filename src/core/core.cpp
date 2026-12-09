#include <windows.h>

#include <cstdio>
#include <mutex>
#include <string>

#include "vi/core/log.h"
#include "vi/core/timer.h"

namespace vi {

int64_t qpc_now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

int64_t qpc_frequency() {
  static const int64_t f = [] {
    LARGE_INTEGER q;
    QueryPerformanceFrequency(&q);
    return q.QuadPart;
  }();
  return f;
}

}  // namespace vi

namespace vi::log {

static Level g_level = Level::Info;
static std::mutex g_mutex;

void set_level(Level l) { g_level = l; }
Level level() { return g_level; }

void write(Level l, const char* file, int line, const char* fmt, ...) {
  static const char* names[] = {"TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL"};
  static const int64_t t0 = qpc_now();
  char msg[2048];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  const char* base = file;
  for (const char* p = file; *p; ++p)
    if (*p == '/' || *p == '\\') base = p + 1;
  std::lock_guard lock(g_mutex);
  std::fprintf(stderr, "[%10.3f] %-5s %s (%s:%d)\n", qpc_to_ms(qpc_now() - t0), names[static_cast<int>(l)], msg,
               base, line);
}

std::string hresult_string(long hr) {
  char buf[512] = {};
  DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                           static_cast<DWORD>(hr), 0, buf, sizeof buf, nullptr);
  while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
  char out[600];
  std::snprintf(out, sizeof out, "0x%08lX%s%s", static_cast<unsigned long>(hr), n ? " " : "", buf);
  return out;
}

}  // namespace vi::log
