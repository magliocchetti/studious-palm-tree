#include <algorithm>
#include <bit>
#include <set>
#include <string>

#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/runtime/cpuid.h"
#include "vi/runtime/topology.h"

using namespace vi::runtime;

VI_TEST(topology_cpu_sets_unique_and_classified) {
  const Topology t = query_topology();
  VI_REQUIRE(t.logical_processor_count() >= 1);
  VI_REQUIRE(!t.classes.empty());
  std::set<uint32_t> ids;
  std::set<std::pair<uint16_t, uint8_t>> lps;
  for (const auto& cs : t.cpu_sets) {
    VI_CHECK(ids.insert(cs.id).second);                                      // CPU set ids unique
    VI_CHECK(lps.insert({cs.group, cs.logical_processor_index}).second);     // one set per logical processor
    VI_CHECK(t.find_cpu_set(cs.id) == &cs);
    VI_CHECK(t.find_by_processor(cs.group, cs.logical_processor_index) == &cs);
  }
  // Every CPU set is in exactly one class and the class carries its EfficiencyClass.
  size_t total = 0;
  for (const auto& c : t.classes) {
    total += c.cpu_set_ids.size();
    VI_CHECK(c.logical_processors == c.cpu_set_ids.size());
    VI_CHECK(c.physical_cores >= 1 && c.physical_cores <= c.logical_processors);
    VI_CHECK(std::is_sorted(c.cpu_set_ids.begin(), c.cpu_set_ids.end()));
    for (uint32_t id : c.cpu_set_ids) {
      const CpuSet* cs = t.find_cpu_set(id);
      VI_REQUIRE(cs != nullptr);
      VI_CHECK_EQ(cs->efficiency_class, c.efficiency_class);
    }
  }
  VI_CHECK_EQ(total, t.cpu_sets.size());
  // Ordering + naming: highest EfficiencyClass first = "performance", lowest last = "efficiency".
  for (size_t i = 1; i < t.classes.size(); ++i) VI_CHECK(t.classes[i - 1].efficiency_class > t.classes[i].efficiency_class);
  VI_CHECK_EQ(t.performance_class().name, std::string("performance"));
  if (t.is_hybrid()) VI_CHECK_EQ(t.efficiency_class().name, std::string("efficiency"));
  VI_INFO("topology: %zu logical processors, %zu classes (hybrid=%d)", t.logical_processor_count(), t.classes.size(),
          t.is_hybrid() ? 1 : 0);
}

VI_TEST(topology_cpu_sets_agree_with_processor_relationships) {
  const Topology t = query_topology();
  VI_REQUIRE(!t.cores.empty());
  uint32_t logical_from_cores = 0;
  for (const auto& c : t.cores) logical_from_cores += c.logical_count;
  VI_CHECK_EQ(static_cast<size_t>(logical_from_cores), t.cpu_sets.size());
  for (const auto& cs : t.cpu_sets) {
    int owners = 0;
    for (const auto& core : t.cores) {
      for (const auto& m : core.group_masks) {
        if (m.group == cs.group && ((m.mask >> cs.logical_processor_index) & 1u)) {
          ++owners;
          // GetLogicalProcessorInformationEx and GetSystemCpuSetInformation must agree on the class.
          VI_CHECK_EQ(core.efficiency_class, cs.efficiency_class);
          if (!core.smt) VI_CHECK_EQ(std::popcount(m.mask), 1);
        }
      }
    }
    VI_CHECK_EQ(owners, 1);
  }
  VI_CHECK(!t.packages.empty());
  VI_CHECK(!t.numa_nodes.empty());
}

VI_TEST(topology_caches_cover_every_processor) {
  const Topology t = query_topology();
  VI_REQUIRE(!t.caches.empty());
  for (const auto& c : t.caches) {
    VI_CHECK(c.level >= 1 && c.level <= 4);
    VI_CHECK(c.size_bytes > 0);
    VI_CHECK(c.line_size > 0 && std::has_single_bit(static_cast<unsigned>(c.line_size)));
    VI_CHECK(c.logical_count >= 1);
  }
  for (const auto& cs : t.cpu_sets) {
    bool l1d = false;
    for (const auto& c : t.caches)
      if (c.level == 1 && (c.kind == CacheKind::Data || c.kind == CacheKind::Unified))
        for (const auto& m : c.group_masks)
          if (m.group == cs.group && ((m.mask >> cs.logical_processor_index) & 1u)) l1d = true;
    VI_CHECK(l1d);
  }
  for (const auto& cls : t.classes) VI_CHECK(cls.llc_bytes > 0);
}

VI_TEST(topology_current_processor_maps_to_class) {
  const int ec = current_efficiency_class();
  VI_CHECK(ec >= 0);
  VI_CHECK(system_topology().find_class(static_cast<uint8_t>(ec)) != nullptr);
}

VI_TEST(topology_json_shape) {
  const auto v = to_json(system_topology());
  VI_REQUIRE(v.find("classes") && v.find("cpu_sets") && v.find("caches") && v.find("cores"));
  VI_CHECK(v.find("classes")->is_array());
  VI_CHECK(v.dump(0).find("\"performance\"") != std::string::npos);
}

// Machine-specific expectations, only when the probed brand string says this is the target SKU.
VI_TEST(topology_target_machine_lunar_lake) {
  const std::string brand = query_host_isa(false).brand;
  if (brand.find("258V") == std::string::npos) VI_SKIP("not the Core Ultra 7 258V target machine: " + brand);
  const Topology t = query_topology();
  VI_CHECK_EQ(t.logical_processor_count(), size_t{8});
  VI_REQUIRE(t.classes.size() == 2);
  VI_CHECK_EQ(t.performance_class().logical_processors, 4u);
  VI_CHECK_EQ(t.efficiency_class().logical_processors, 4u);
  for (const auto& c : t.cores) VI_CHECK(!c.smt);  // Lion Cove/Skymont here: no SMT
  // P-cores share an L3; LP E-cores have no L3 (their last level is the shared L2).
  VI_CHECK_EQ(t.performance_class().llc_level, uint8_t{3});
  VI_CHECK_EQ(t.efficiency_class().llc_level, uint8_t{2});
}
