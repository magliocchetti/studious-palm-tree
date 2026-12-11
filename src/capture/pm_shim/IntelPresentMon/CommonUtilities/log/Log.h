#pragma once
// studious-palm-tree shim for PresentMon's IntelPresentMon/CommonUtilities/log/Log.h (original code, written for this
// project). It is overlaid into <build>/pm_subset by src/capture/cmake/ViPresentData.cmake so the vendored
// PresentData / metrics sources compile WITHOUT the PresentMon logging stack (channels, drivers, cereal, ...).
//
// Contract (docs/PHASE1_DESIGN.md "capture" (1)):
//   * header-only, no link dependency at all (in particular not on vi_core, whose PUBLIC vi_build_flags would
//     otherwise leak _WIN32_WINNT=0x0A00 / /W4 / /arch:AVX2 into the vendored targets);
//   * the fluent pmlog_* chains used by the vendored subset compile: .note(...), .pmwatch(x), .hr(), .hr(code),
//     .first(n), .code(x), .diag(), .every(n) ...;
//   * by default NOTHING is emitted. A process may install one runtime sink (a plain function pointer) with
//     pmon::util::log::SetSink(); vi_capture does so to forward PresentData warnings to vi::log.
//
// The interface mirrors the subset of upstream names the vendored files use (Level values, GlobalPolicy::
// Get().GetLogLevel(), pmlog_* macro names); the implementation is independent.
// The std headers upstream's log stack pulls in transitively (EntryBuilder.h, Entry.h, Subsystem.h, ...) are
// included too, so vendored files that rely on them (e.g. std::format, std::function) keep compiling.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace pmon::util::log {

// Same numeric order as upstream: a larger value is more verbose.
enum class Level : uint16_t {
  None = 0,
  Fatal = 10,
  Error = 20,
  Warning = 30,
  Info = 40,
  Performance = 50,
  Debug = 60,
  Verbose = 70,
  Verbose2 = 80,
  EndOfEnumKeys,
};

// Runtime sink: (level, source file, source line, composed text). Must be thread-safe and must not throw.
using SinkFn = void (*)(Level level, const char* file, int line, const std::string& text) noexcept;

namespace detail {
inline std::atomic<SinkFn> g_sink{nullptr};
// Entries below or at this level are forwarded to the sink (default: warnings and worse).
inline std::atomic<uint16_t> g_level{static_cast<uint16_t>(Level::Warning)};
// Number of entries handed to a sink since process start (tests use it to prove "emit nothing").
inline std::atomic<uint64_t> g_emitted{0};
}  // namespace detail

inline void SetSink(SinkFn sink, Level max_level = Level::Warning) noexcept {
  detail::g_level.store(static_cast<uint16_t>(max_level), std::memory_order_relaxed);
  detail::g_sink.store(sink, std::memory_order_release);
}
inline SinkFn GetSink() noexcept { return detail::g_sink.load(std::memory_order_acquire); }
inline uint64_t EmittedCount() noexcept { return detail::g_emitted.load(std::memory_order_relaxed); }

// Upstream exposes the active log level through GlobalPolicy::Get().GetLogLevel(); PresentMonTraceSession.cpp
// uses it to decide whether to collect ETW latency statistics (only at Debug or more verbose).
class GlobalPolicy {
 public:
  static GlobalPolicy& Get() noexcept {
    static GlobalPolicy policy;
    return policy;
  }
  Level GetLogLevel() const noexcept {
    return GetSink() ? static_cast<Level>(detail::g_level.load(std::memory_order_relaxed)) : Level::None;
  }
};

// Fluent entry. Every member returns *this; the destructor forwards the composed text to the sink (if one is
// installed and the level passes). Formatting work is skipped entirely when no sink is installed.
class EntryBuilder {
 public:
  EntryBuilder(Level level, const char* file, int line) noexcept
      : level_(level), file_(file), line_(line), sink_(GetSink()) {
    if (sink_ && static_cast<uint16_t>(level_) > detail::g_level.load(std::memory_order_relaxed)) sink_ = nullptr;
  }
  EntryBuilder(const EntryBuilder&) = delete;
  EntryBuilder& operator=(const EntryBuilder&) = delete;
  ~EntryBuilder() {
    if (!sink_) return;
    detail::g_emitted.fetch_add(1, std::memory_order_relaxed);
    sink_(level_, file_, line_, text_);
  }

  EntryBuilder& note() noexcept { return *this; }
  template <class T>
  EntryBuilder& note(const T& value) noexcept {
    append("", value);
    return *this;
  }
  template <class T>
  EntryBuilder& watch(const char* symbol, const T& value) noexcept {
    append(symbol, value);
    return *this;
  }
  EntryBuilder& hr() noexcept { return *this; }
  template <class T>
  EntryBuilder& hr(const T& code) noexcept {
    append("hr", code);
    return *this;
  }
  template <class T>
  EntryBuilder& code(const T& value) noexcept {
    append("code", value);
    return *this;
  }
  template <class... T>
  EntryBuilder& first(T&&...) noexcept { return *this; }
  template <class... T>
  EntryBuilder& every(T&&...) noexcept { return *this; }
  template <class... T>
  EntryBuilder& diag(T&&...) noexcept { return *this; }
  template <class... T>
  EntryBuilder& no_trace(T&&...) noexcept { return *this; }

  // Lets `!!(cond) || pmlog_warn("...")` (PresentData/Debug.hpp, DebugAssert in NDEBUG builds) compile: an
  // entry is never "true", so the expression's value is the condition's.
  explicit operator bool() const noexcept { return false; }

 private:
  template <class T>
  void append(const char* symbol, const T& value) noexcept {
    if (!sink_) return;
    try {
      std::ostringstream os;
      if (symbol && *symbol) os << (text_.empty() ? "" : " ") << symbol << '=';
      else if (!text_.empty()) os << ' ';
      if constexpr (std::is_enum_v<T>) os << static_cast<std::underlying_type_t<T>>(value);
      else if constexpr (requires(std::ostream& o, const T& v) { o << v; }) os << value;
      else os << "<?>";
      text_ += os.str();
    } catch (...) {
      // Logging must never throw into the ETW callback.
    }
  }

  Level level_;
  const char* file_;
  int line_;
  SinkFn sink_;
  std::string text_;
};

}  // namespace pmon::util::log

#define pmlog_(lvl) ::pmon::util::log::EntryBuilder((lvl), __FILE__, __LINE__)
#define pmlog_fatal pmlog_(::pmon::util::log::Level::Fatal).note
#define pmlog_error pmlog_(::pmon::util::log::Level::Error).note
#define pmlog_warn pmlog_(::pmon::util::log::Level::Warning).note
#define pmlog_info pmlog_(::pmon::util::log::Level::Info).note
#define pmlog_dbg pmlog_(::pmon::util::log::Level::Debug).note
#define pmlog_verb(vtag) pmlog_(::pmon::util::log::Level::Verbose).note
#define pmlog_verb2(v2tag) pmlog_(::pmon::util::log::Level::Verbose2).note
#define pmlog_perf(ptag) pmlog_(::pmon::util::log::Level::Performance).note
#define pmwatch(expr) watch(#expr, (expr))
