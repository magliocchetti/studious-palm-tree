#include <string>

#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/runtime/probe.h"

using namespace vi::runtime;

VI_TEST(probe_without_benchmarks_has_all_sections) {
  const auto v = probe_cpu(false);
  VI_REQUIRE(v.is_object());
  VI_CHECK(v.find("topology") != nullptr);
  VI_CHECK(v.find("cpuid") != nullptr);
  VI_CHECK(v.find("memory") != nullptr);
  VI_CHECK(v.find("power") != nullptr);
  VI_CHECK(v.find("bench") == nullptr);
  const std::string s = v.dump(0);
  VI_CHECK(s.find("\"features\"") != std::string::npos);
  VI_CHECK(s.find("\"large_pages\"") != std::string::npos);
}

VI_TEST(probe_memory_and_power_fields) {
  const auto m = probe_memory();
  VI_REQUIRE(m.find("total_phys") != nullptr);
  const auto& tp = std::get<uint64_t>(m.find("total_phys")->storage());
  VI_CHECK(tp > 0);
  VI_CHECK(m.find("allocation_granularity") != nullptr);
  const auto p = probe_power();
  VI_CHECK(p.find("ac_line_status") != nullptr);
  VI_CHECK(p.find("active_scheme_guid") != nullptr);
  VI_INFO("power: %s", p.dump(0).c_str());
}

VI_TEST(probe_with_smoke_benchmarks) {
  const auto v = probe_cpu(true, CpuBenchConfig::smoke());
  VI_REQUIRE(v.find("bench") != nullptr);
  VI_CHECK(v.find("bench")->find("classes") != nullptr);
}
