#pragma once
// Leveled, thread-safe logging to stderr. printf-style to keep zero-cost when filtered.
#include <cstdarg>
#include <string>

namespace vi::log {

enum class Level : int { Trace = 0, Debug, Info, Warn, Error, Fatal };

void set_level(Level l);
Level level();
void write(Level l, const char* file, int line, const char* fmt, ...);
std::string hresult_string(long hr);

}  // namespace vi::log

#define VI_LOG(lvl, ...)                                                        \
  do {                                                                          \
    if (static_cast<int>(lvl) >= static_cast<int>(::vi::log::level()))         \
      ::vi::log::write(lvl, __FILE__, __LINE__, __VA_ARGS__);                   \
  } while (0)
#define VI_TRACE(...) VI_LOG(::vi::log::Level::Trace, __VA_ARGS__)
#define VI_DEBUG(...) VI_LOG(::vi::log::Level::Debug, __VA_ARGS__)
#define VI_INFO(...) VI_LOG(::vi::log::Level::Info, __VA_ARGS__)
#define VI_WARN(...) VI_LOG(::vi::log::Level::Warn, __VA_ARGS__)
#define VI_ERROR(...) VI_LOG(::vi::log::Level::Error, __VA_ARGS__)
