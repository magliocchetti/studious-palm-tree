#pragma once
// High-resolution timing on QueryPerformanceCounter (invariant TSC-backed on this platform).
#include <cstdint>

namespace vi {

int64_t qpc_now();
int64_t qpc_frequency();

inline double qpc_to_ms(int64_t ticks) { return static_cast<double>(ticks) * 1000.0 / static_cast<double>(qpc_frequency()); }
inline double qpc_to_ns(int64_t ticks) { return static_cast<double>(ticks) * 1.0e9 / static_cast<double>(qpc_frequency()); }

class Stopwatch {
 public:
  Stopwatch() : start_(qpc_now()) {}
  void reset() { start_ = qpc_now(); }
  int64_t elapsed_ticks() const { return qpc_now() - start_; }
  double elapsed_ms() const { return qpc_to_ms(elapsed_ticks()); }
  double elapsed_ns() const { return qpc_to_ns(elapsed_ticks()); }

 private:
  int64_t start_;
};

}  // namespace vi
