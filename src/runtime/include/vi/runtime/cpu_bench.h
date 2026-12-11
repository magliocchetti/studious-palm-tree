#pragma once
// Bounded CPU micro-benchmarks per core class. Every measurement runs on threads HARD-pinned (ScopedPin) to specific
// logical processors chosen from the topology (never hard-coded indices) and reports the median of N samples.
//
//   * latency    : dependent pointer chase over a random cyclic permutation (Sattolo) of 64-byte lines, per buffer
//                  size; one P-core and one E-core thread. 4 KiB pages, so large sizes include TLB-miss cost.
//   * int_add    : JIT-generated chain of 64 dependent `add rax, r8` per loop iteration -> adds/ns ~= core GHz.
//                  The JIT result (rax == 64 * iterations) is verified.
//   * fma        : AVX2 FMA throughput, 12 independent 8-wide accumulators, GFLOPS = 2 * 8 * 12 * iterations / time.
//                  12 covers a 4-cycle latency on 2 FMA pipes; both figures are unverified for Lion Cove / Skymont.
//   * bandwidth  : read / write / copy (AVX2, regular temporal stores; copy counts bytes read + written, STREAM
//                  convention) over `bandwidth_bytes` buffers split across 1 P thread, all P, all E and all threads.
//   * ping-pong  : one-way core-to-core latency via a shared cache line (round trip / 2) for P<->P, P<->E, E<->E.
// A global deadline (time_budget_s) bounds the whole run; anything that does not fit is skipped and reported.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/runtime/topology.h"

namespace vi::runtime {

struct CpuBenchConfig {
  std::vector<size_t> latency_sizes = {16u << 10, 256u << 10, 2u << 20, 8u << 20, 32u << 20, 256u << 20};
  double latency_sample_ms = 25.0;    // target duration per latency sample (load count calibrated per size/class)
  double compute_sample_ms = 25.0;    // target duration per int-add / FMA sample
  size_t bandwidth_bytes = size_t{256} << 20;
  int bandwidth_passes = 2;           // passes over the buffer per sample
  uint32_t pingpong_round_trips = 20000;  // per sample
  int samples = 5;                    // median of this many samples
  double time_budget_s = 45.0;
  bool run_latency = true;
  bool run_compute = true;
  bool run_bandwidth = true;
  bool run_pingpong = true;

  // Tiny configuration for smoke tests (sub-second).
  static CpuBenchConfig smoke();
};

struct LatencyPoint {
  size_t bytes = 0;
  double ns_per_load = 0;
};

struct ClassBench {
  std::string class_name;
  uint8_t efficiency_class = 0;
  uint32_t cpu_set_id = 0;
  bool pinned = false;
  std::vector<LatencyPoint> latency;
  double int_add_per_ns = 0;      // dependent adds per ns (~ effective GHz)
  bool int_add_verified = false;  // JIT returned the expected sum
  double fma_gflops = 0;          // single thread, FP32
};

struct BandwidthPoint {
  std::string label;              // "1xP", "allP", "allE", "all"
  uint32_t threads = 0;
  double read_gbps = 0;           // GB/s = 1e9 bytes/s
  double write_gbps = 0;
  double copy_gbps = 0;           // (bytes read + bytes written) / s
};

struct PingPongPoint {
  std::string label;              // "P<->P", "P<->E", "E<->E"
  uint32_t cpu_set_a = 0;
  uint32_t cpu_set_b = 0;
  double one_way_ns = 0;
};

struct CpuBenchResult {
  std::vector<ClassBench> classes;
  std::vector<BandwidthPoint> bandwidth;
  std::vector<PingPongPoint> pingpong;
  double elapsed_s = 0;
  bool budget_exhausted = false;
  std::vector<std::string> notes;  // skipped measurements and why
};

CpuBenchResult run_cpu_bench(const CpuBenchConfig& cfg = {}, const Topology& topo = system_topology());
json::Value to_json(const CpuBenchResult& r);

// Exposed for tests: runs the JIT dependent-add kernel `iterations` times; returns the kernel's rax (64 * iterations
// when correct) or 0 if the JIT could not be created.
uint64_t run_int_add_chain(uint64_t iterations);

}  // namespace vi::runtime
