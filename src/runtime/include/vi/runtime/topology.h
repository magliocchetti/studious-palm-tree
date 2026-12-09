#pragma once
// CPU topology discovery for hybrid (P/E-core) Windows machines.
//
// Sources:
//   * GetSystemCpuSetInformation  -> one CpuSet per logical processor (Id, Group, LogicalProcessorIndex, CoreIndex,
//                                    LastLevelCacheIndex, NumaNodeIndex, EfficiencyClass, SchedulingClass, flags).
//   * GetLogicalProcessorInformationEx(RelationAll) -> physical cores (EfficiencyClass, SMT flag), caches
//                                    (level/type/size/associativity/line size + group masks), NUMA nodes, packages.
//
// Core classes are derived ONLY from the EfficiencyClass values reported by the OS (never from hard-coded logical
// processor indices): the highest EfficiencyClass is the "performance" class, the lowest the "efficiency" class,
// anything in between is "intermediate". On a non-hybrid machine there is a single class, which is both.
#include <cstdint>
#include <string>
#include <vector>

#include "vi/core/json.h"

namespace vi::runtime {

struct GroupMask {
  uint16_t group = 0;
  uint64_t mask = 0;  // KAFFINITY bitmask of logical processors (within `group`)
};

struct CpuSet {
  uint32_t id = 0;                       // CPU Set ID (what SetThreadSelectedCpuSets takes)
  uint16_t group = 0;                    // processor group
  uint8_t logical_processor_index = 0;   // group-relative logical processor number
  uint8_t core_index = 0;                // group-relative index of the physical core
  uint8_t last_level_cache_index = 0;    // CPU sets sharing a LLC share this value
  uint8_t numa_node_index = 0;
  uint8_t efficiency_class = 0;          // higher = more performant (and less efficient)
  uint8_t scheduling_class = 0;
  bool parked = false;
  bool allocated = false;
  bool allocated_to_target_process = false;
  bool realtime = false;
  uint64_t allocation_tag = 0;
};

struct PhysicalCore {
  uint8_t efficiency_class = 0;
  bool smt = false;                      // LTP_PC_SMT: more than one logical processor on this core
  uint16_t relative_performance = 0;     // PROCESSOR_RELATIONSHIP.RelativePerformance (0 if not reported)
  uint16_t relative_efficiency = 0;      // PROCESSOR_RELATIONSHIP.RelativeEfficiency  (0 if not reported)
  std::vector<GroupMask> group_masks;
  uint32_t logical_count = 0;            // popcount over group_masks
};

enum class CacheKind : uint8_t { Unified, Instruction, Data, Trace, Unknown };

struct Cache {
  uint8_t level = 0;
  CacheKind kind = CacheKind::Unknown;
  uint32_t size_bytes = 0;
  uint8_t associativity = 0;             // CACHE_FULLY_ASSOCIATIVE (0xFF) = fully associative
  uint16_t line_size = 0;
  std::vector<GroupMask> group_masks;    // logical processors sharing this cache instance
  uint32_t logical_count = 0;
};

struct NumaNode {
  uint32_t node_number = 0;
  std::vector<GroupMask> group_masks;
};

struct Package {
  std::vector<GroupMask> group_masks;
};

struct CoreClass {
  uint8_t efficiency_class = 0;
  std::string name;                      // "performance", "efficiency" or "intermediate"
  std::vector<uint32_t> cpu_set_ids;     // ascending
  uint32_t physical_cores = 0;
  uint32_t logical_processors = 0;
  uint32_t l2_bytes_per_instance = 0;    // largest unified/data L2 instance seen by this class (0 if unknown)
  uint32_t llc_bytes = 0;                // largest cache instance (any level) reachable from this class
  uint8_t llc_level = 0;
};

struct Topology {
  std::vector<CpuSet> cpu_sets;          // ascending by id
  std::vector<PhysicalCore> cores;
  std::vector<Cache> caches;
  std::vector<NumaNode> numa_nodes;
  std::vector<Package> packages;
  std::vector<CoreClass> classes;        // descending EfficiencyClass: classes.front() = performance

  size_t logical_processor_count() const { return cpu_sets.size(); }
  bool is_hybrid() const { return classes.size() >= 2; }
  const CoreClass& performance_class() const { return classes.front(); }
  const CoreClass& efficiency_class() const { return classes.back(); }
  const CoreClass* find_class(uint8_t efficiency_class) const;
  const CpuSet* find_cpu_set(uint32_t id) const;
  const CpuSet* find_by_processor(uint16_t group, uint8_t number) const;
  // EfficiencyClass of logical processor (group, number); -1 if unknown.
  int efficiency_class_of(uint16_t group, uint8_t number) const;
};

// Queries the OS. Throws std::runtime_error if the topology APIs fail or report nothing.
Topology query_topology();
// Process-wide cached topology (computed on first use, thread-safe).
const Topology& system_topology();
// EfficiencyClass of the logical processor the calling thread is executing on at this instant (-1 if unknown).
int current_efficiency_class();
// Group/number of the logical processor the calling thread is executing on at this instant.
void current_processor(uint16_t& group, uint8_t& number);

const char* to_string(CacheKind k);
json::Value to_json(const Topology& t);

}  // namespace vi::runtime
