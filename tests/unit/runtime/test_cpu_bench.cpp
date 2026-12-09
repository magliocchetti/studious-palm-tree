#include <cmath>
#include <string>

#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/runtime/cpu_bench.h"
#include "vi/runtime/topology.h"

using namespace vi::runtime;

namespace {
bool finite_positive(double v) { return std::isfinite(v) && v > 0.0; }
}  // namespace

VI_TEST(bench_int_add_jit_computes_expected_sum) {
  VI_CHECK_EQ(run_int_add_chain(1), uint64_t{64});
  VI_CHECK_EQ(run_int_add_chain(12345), uint64_t{12345} * 64);
  VI_CHECK_EQ(run_int_add_chain(0), uint64_t{0});
}

// Smoke run with tiny sizes: asserts only that every measurement produced a finite positive value (never a
// performance threshold - the machine may be loaded by other builds).
VI_TEST(bench_smoke_all_measurements_finite_positive) {
  const Topology& t = system_topology();
  const CpuBenchConfig cfg = CpuBenchConfig::smoke();
  const CpuBenchResult r = run_cpu_bench(cfg, t);
  VI_CHECK(!r.budget_exhausted);
  VI_CHECK(r.elapsed_s > 0.0 && r.elapsed_s < cfg.time_budget_s + 10.0);
  VI_REQUIRE(r.classes.size() == t.classes.size());
  for (const auto& c : r.classes) {
    VI_CHECK(c.pinned);
    VI_CHECK_EQ(c.latency.size(), cfg.latency_sizes.size());
    for (const auto& p : c.latency) VI_CHECK(finite_positive(p.ns_per_load));
    VI_CHECK(c.int_add_verified);
    VI_CHECK(finite_positive(c.int_add_per_ns));
    VI_CHECK(finite_positive(c.fma_gflops));
  }
  const size_t expect_bw = 2 /*1xP, allP*/ + (t.is_hybrid() ? 1 : 0) /*allE*/ + 1 /*all*/;
  VI_CHECK_EQ(r.bandwidth.size(), expect_bw);
  for (const auto& b : r.bandwidth) {
    VI_CHECK(b.threads >= 1);
    VI_CHECK(finite_positive(b.read_gbps) && finite_positive(b.write_gbps) && finite_positive(b.copy_gbps));
  }
  if (t.performance_class().physical_cores >= 2) VI_CHECK(!r.pingpong.empty());
  for (const auto& p : r.pingpong) VI_CHECK(finite_positive(p.one_way_ns));
  const auto j = to_json(r);
  VI_REQUIRE(j.find("classes") && j.find("bandwidth") && j.find("pingpong"));
  VI_INFO("cpu bench smoke: %.2f s, %zu notes", r.elapsed_s, r.notes.size());
}

// Default (full-size) configuration under a short budget: expensive steps (256 MiB chain, bandwidth buffers) must be
// skipped up front rather than overrunning. Generous slack: this checks the mechanism, not machine speed.
VI_TEST(bench_default_config_stays_within_short_budget) {
  CpuBenchConfig cfg;
  cfg.time_budget_s = 3.0;
  const CpuBenchResult r = run_cpu_bench(cfg);
  VI_CHECK(r.budget_exhausted);
  VI_CHECK(!r.notes.empty());
  VI_CHECK(r.elapsed_s < cfg.time_budget_s + 5.0);
  for (const auto& c : r.classes)
    for (const auto& p : c.latency) VI_CHECK(finite_positive(p.ns_per_load));
  VI_INFO("default config with 3 s budget: %.2f s, %zu skipped steps", r.elapsed_s, r.notes.size());
}

VI_TEST(bench_respects_time_budget) {
  CpuBenchConfig cfg = CpuBenchConfig::smoke();
  cfg.time_budget_s = 0.0;  // already expired: everything must be skipped quickly and reported
  const CpuBenchResult r = run_cpu_bench(cfg);
  VI_CHECK(r.budget_exhausted);
  VI_CHECK(!r.notes.empty());
  VI_CHECK(r.elapsed_s < 30.0);
}
