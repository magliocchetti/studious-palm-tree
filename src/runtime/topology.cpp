#include "vi/runtime/topology.h"

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include "vi/core/log.h"

namespace vi::runtime {
namespace {

std::string win32_error(const char* what, DWORD err) {
  return std::string(what) + " failed: " + vi::log::hresult_string(static_cast<long>(HRESULT_FROM_WIN32(err)));
}

// Copies `count` GROUP_AFFINITY entries that start at `first`, but only if they lie entirely inside the record
// [record, record + record_size). Returns false (and copies nothing) on any out-of-bounds count.
bool copy_group_masks(const std::byte* record, size_t record_size, const GROUP_AFFINITY* first, size_t count,
                      std::vector<GroupMask>& out) {
  const auto* begin = reinterpret_cast<const std::byte*>(first);
  if (begin < record) return false;
  const size_t offset = static_cast<size_t>(begin - record);
  if (offset > record_size) return false;
  if (count > (record_size - offset) / sizeof(GROUP_AFFINITY)) return false;
  for (size_t i = 0; i < count; ++i) {
    GROUP_AFFINITY ga;
    std::memcpy(&ga, begin + i * sizeof(GROUP_AFFINITY), sizeof ga);  // records are only 4-byte aligned
    out.push_back({ga.Group, static_cast<uint64_t>(ga.Mask)});
  }
  return true;
}

uint32_t popcount_masks(const std::vector<GroupMask>& masks) {
  uint32_t n = 0;
  for (const auto& m : masks) n += static_cast<uint32_t>(std::popcount(m.mask));
  return n;
}

bool masks_contain(const std::vector<GroupMask>& masks, uint16_t group, uint8_t lp) {
  for (const auto& m : masks)
    if (m.group == group && lp < 64 && (m.mask >> lp) & 1u) return true;
  return false;
}

CacheKind to_kind(PROCESSOR_CACHE_TYPE t) {
  switch (t) {
    case CacheUnified: return CacheKind::Unified;
    case CacheInstruction: return CacheKind::Instruction;
    case CacheData: return CacheKind::Data;
    case CacheTrace: return CacheKind::Trace;
    default: return CacheKind::Unknown;
  }
}

void query_cpu_sets(Topology& t) {
  ULONG needed = 0;
  HANDLE proc = GetCurrentProcess();
  std::vector<std::byte> buf;
  for (int attempt = 0; attempt < 4; ++attempt) {
    if (GetSystemCpuSetInformation(buf.empty() ? nullptr : reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buf.data()),
                                   static_cast<ULONG>(buf.size()), &needed, proc, 0)) {
      buf.resize(needed);
      break;
    }
    const DWORD err = GetLastError();
    if (err != ERROR_INSUFFICIENT_BUFFER || needed == 0) throw std::runtime_error(win32_error("GetSystemCpuSetInformation", err));
    buf.resize(needed);
  }
  // Walk variable-size records; every access is bounds-checked against the returned length.
  constexpr size_t kHeader = offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet);
  size_t off = 0;
  while (off + kHeader <= buf.size()) {
    SYSTEM_CPU_SET_INFORMATION rec{};
    std::memcpy(&rec, buf.data() + off, kHeader);
    const size_t size = rec.Size;
    if (size < kHeader || size > buf.size() - off) break;  // malformed / truncated record
    if (rec.Type == CpuSetInformation && size >= offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet.AllocationTag) + sizeof(DWORD64)) {
      std::memcpy(&rec, buf.data() + off, std::min(size, sizeof rec));
      CpuSet cs;
      cs.id = rec.CpuSet.Id;
      cs.group = rec.CpuSet.Group;
      cs.logical_processor_index = rec.CpuSet.LogicalProcessorIndex;
      cs.core_index = rec.CpuSet.CoreIndex;
      cs.last_level_cache_index = rec.CpuSet.LastLevelCacheIndex;
      cs.numa_node_index = rec.CpuSet.NumaNodeIndex;
      cs.efficiency_class = rec.CpuSet.EfficiencyClass;
      cs.scheduling_class = rec.CpuSet.SchedulingClass;
      cs.parked = (rec.CpuSet.AllFlags & SYSTEM_CPU_SET_INFORMATION_PARKED) != 0;
      cs.allocated = (rec.CpuSet.AllFlags & SYSTEM_CPU_SET_INFORMATION_ALLOCATED) != 0;
      cs.allocated_to_target_process = (rec.CpuSet.AllFlags & SYSTEM_CPU_SET_INFORMATION_ALLOCATED_TO_TARGET_PROCESS) != 0;
      cs.realtime = (rec.CpuSet.AllFlags & SYSTEM_CPU_SET_INFORMATION_REALTIME) != 0;
      cs.allocation_tag = rec.CpuSet.AllocationTag;
      t.cpu_sets.push_back(cs);
    }
    off += size;
  }
  std::sort(t.cpu_sets.begin(), t.cpu_sets.end(), [](const CpuSet& a, const CpuSet& b) { return a.id < b.id; });
}

void query_slpi(Topology& t) {
  DWORD len = 0;
  std::vector<std::byte> buf;
  for (int attempt = 0; attempt < 4; ++attempt) {
    if (GetLogicalProcessorInformationEx(
            RelationAll, buf.empty() ? nullptr : reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
            &len)) {
      buf.resize(len);
      break;
    }
    const DWORD err = GetLastError();
    if (err != ERROR_INSUFFICIENT_BUFFER || len == 0) throw std::runtime_error(win32_error("GetLogicalProcessorInformationEx", err));
    buf.resize(len);
  }
  constexpr size_t kHeader = offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor);
  size_t off = 0;
  while (off + kHeader <= buf.size()) {
    const std::byte* rec = buf.data() + off;
    LOGICAL_PROCESSOR_RELATIONSHIP rel;
    DWORD size;
    std::memcpy(&rel, rec + offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Relationship), sizeof rel);
    std::memcpy(&size, rec + offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Size), sizeof size);
    if (size < kHeader || size > buf.size() - off) break;
    const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(rec);
    switch (rel) {
      case RelationProcessorCore:
      case RelationProcessorPackage: {
        if (size < kHeader + offsetof(PROCESSOR_RELATIONSHIP, GroupMask)) break;
        PROCESSOR_RELATIONSHIP pr;
        std::memcpy(&pr, &info->Processor, offsetof(PROCESSOR_RELATIONSHIP, GroupMask));
        std::vector<GroupMask> masks;
        if (!copy_group_masks(rec, size, info->Processor.GroupMask, pr.GroupCount, masks)) break;
        if (rel == RelationProcessorCore) {
          PhysicalCore c;
          c.efficiency_class = pr.EfficiencyClass;
          c.smt = (pr.Flags & LTP_PC_SMT) != 0;
          c.relative_performance = pr.RelativePerformance;
          c.relative_efficiency = pr.RelativeEfficiency;
          c.group_masks = std::move(masks);
          c.logical_count = popcount_masks(c.group_masks);
          t.cores.push_back(std::move(c));
        } else {
          t.packages.push_back({std::move(masks)});
        }
        break;
      }
      case RelationCache: {
        if (size < kHeader + offsetof(CACHE_RELATIONSHIP, GroupMask)) break;
        CACHE_RELATIONSHIP cr;
        std::memcpy(&cr, &info->Cache, offsetof(CACHE_RELATIONSHIP, GroupMask));
        // GroupCount is 0 on OS versions predating multi-group cache reporting; GroupMask is then the single mask.
        const size_t n = cr.GroupCount ? cr.GroupCount : 1;
        Cache c;
        c.level = cr.Level;
        c.kind = to_kind(cr.Type);
        c.size_bytes = cr.CacheSize;
        c.associativity = cr.Associativity;
        c.line_size = cr.LineSize;
        if (!copy_group_masks(rec, size, info->Cache.GroupMasks, n, c.group_masks)) break;
        c.logical_count = popcount_masks(c.group_masks);
        t.caches.push_back(std::move(c));
        break;
      }
      case RelationNumaNode:
      case RelationNumaNodeEx: {
        if (size < kHeader + offsetof(NUMA_NODE_RELATIONSHIP, GroupMask)) break;
        NUMA_NODE_RELATIONSHIP nr;
        std::memcpy(&nr, &info->NumaNode, offsetof(NUMA_NODE_RELATIONSHIP, GroupMask));
        const size_t n = nr.GroupCount ? nr.GroupCount : 1;
        NumaNode node;
        node.node_number = nr.NodeNumber;
        if (!copy_group_masks(rec, size, info->NumaNode.GroupMasks, n, node.group_masks)) break;
        // RelationAll may report a node under both RelationNumaNode and RelationNumaNodeEx: keep one.
        const bool dup = std::any_of(t.numa_nodes.begin(), t.numa_nodes.end(),
                                     [&](const NumaNode& x) { return x.node_number == node.node_number; });
        if (!dup) t.numa_nodes.push_back(std::move(node));
        break;
      }
      default:
        break;  // RelationGroup / Die / Module / SharedComputeUnit: not needed by the runtime
    }
    off += size;
  }
}

void classify(Topology& t) {
  std::set<uint8_t, std::greater<>> classes;
  for (const auto& cs : t.cpu_sets) classes.insert(cs.efficiency_class);
  for (const uint8_t ec : classes) {
    CoreClass cc;
    cc.efficiency_class = ec;
    if (ec == *classes.begin())
      cc.name = "performance";
    else if (ec == *classes.rbegin())
      cc.name = "efficiency";
    else
      cc.name = "intermediate";
    std::set<std::pair<uint16_t, uint8_t>> cores;
    for (const auto& cs : t.cpu_sets) {
      if (cs.efficiency_class != ec) continue;
      cc.cpu_set_ids.push_back(cs.id);
      cores.insert({cs.group, cs.core_index});
      // Cache sizes visible from this class: the L2 instance and the largest (last-level) instance covering it.
      for (const auto& c : t.caches) {
        if (!masks_contain(c.group_masks, cs.group, cs.logical_processor_index)) continue;
        if (c.kind == CacheKind::Instruction) continue;
        if (c.level == 2) cc.l2_bytes_per_instance = std::max(cc.l2_bytes_per_instance, c.size_bytes);
        if (c.level > cc.llc_level || (c.level == cc.llc_level && c.size_bytes > cc.llc_bytes)) {
          cc.llc_level = c.level;
          cc.llc_bytes = c.size_bytes;
        }
      }
    }
    cc.physical_cores = static_cast<uint32_t>(cores.size());
    cc.logical_processors = static_cast<uint32_t>(cc.cpu_set_ids.size());
    t.classes.push_back(std::move(cc));
  }
}

json::Value masks_json(const std::vector<GroupMask>& masks) {
  json::Value a = json::Value::array();
  for (const auto& m : masks) {
    json::Value g;
    g["group"] = m.group;
    char hex[32];
    std::snprintf(hex, sizeof hex, "0x%llx", static_cast<unsigned long long>(m.mask));
    g["mask"] = hex;
    a.push(std::move(g));
  }
  return a;
}

}  // namespace

const CoreClass* Topology::find_class(uint8_t ec) const {
  for (const auto& c : classes)
    if (c.efficiency_class == ec) return &c;
  return nullptr;
}

const CpuSet* Topology::find_cpu_set(uint32_t id) const {
  auto it = std::lower_bound(cpu_sets.begin(), cpu_sets.end(), id, [](const CpuSet& c, uint32_t v) { return c.id < v; });
  return (it != cpu_sets.end() && it->id == id) ? &*it : nullptr;
}

const CpuSet* Topology::find_by_processor(uint16_t group, uint8_t number) const {
  for (const auto& c : cpu_sets)
    if (c.group == group && c.logical_processor_index == number) return &c;
  return nullptr;
}

int Topology::efficiency_class_of(uint16_t group, uint8_t number) const {
  const CpuSet* c = find_by_processor(group, number);
  return c ? c->efficiency_class : -1;
}

Topology query_topology() {
  Topology t;
  query_cpu_sets(t);
  if (t.cpu_sets.empty()) throw std::runtime_error("GetSystemCpuSetInformation returned no CPU sets");
  query_slpi(t);
  classify(t);
  return t;
}

const Topology& system_topology() {
  static const Topology t = query_topology();
  return t;
}

void current_processor(uint16_t& group, uint8_t& number) {
  PROCESSOR_NUMBER pn{};
  GetCurrentProcessorNumberEx(&pn);
  group = pn.Group;
  number = pn.Number;
}

int current_efficiency_class() {
  uint16_t g;
  uint8_t n;
  current_processor(g, n);
  return system_topology().efficiency_class_of(g, n);
}

const char* to_string(CacheKind k) {
  switch (k) {
    case CacheKind::Unified: return "unified";
    case CacheKind::Instruction: return "instruction";
    case CacheKind::Data: return "data";
    case CacheKind::Trace: return "trace";
    default: return "unknown";
  }
}

json::Value to_json(const Topology& t) {
  json::Value v;
  v["logical_processors"] = static_cast<uint64_t>(t.logical_processor_count());
  v["physical_cores"] = static_cast<uint64_t>(t.cores.size());
  v["hybrid"] = t.is_hybrid();
  json::Value classes = json::Value::array();
  for (const auto& c : t.classes) {
    json::Value j;
    j["name"] = c.name;
    j["efficiency_class"] = c.efficiency_class;
    j["physical_cores"] = c.physical_cores;
    j["logical_processors"] = c.logical_processors;
    json::Value ids = json::Value::array();
    for (uint32_t id : c.cpu_set_ids) ids.push(id);
    j["cpu_set_ids"] = std::move(ids);
    j["l2_bytes_per_instance"] = c.l2_bytes_per_instance;
    j["llc_level"] = c.llc_level;
    j["llc_bytes"] = c.llc_bytes;
    classes.push(std::move(j));
  }
  v["classes"] = std::move(classes);
  json::Value sets = json::Value::array();
  for (const auto& cs : t.cpu_sets) {
    json::Value j;
    j["id"] = cs.id;
    j["group"] = cs.group;
    j["logical_processor_index"] = cs.logical_processor_index;
    j["core_index"] = cs.core_index;
    j["last_level_cache_index"] = cs.last_level_cache_index;
    j["numa_node_index"] = cs.numa_node_index;
    j["efficiency_class"] = cs.efficiency_class;
    j["scheduling_class"] = cs.scheduling_class;
    j["parked"] = cs.parked;
    j["allocated"] = cs.allocated;
    j["allocated_to_target_process"] = cs.allocated_to_target_process;
    j["realtime"] = cs.realtime;
    j["allocation_tag"] = cs.allocation_tag;
    sets.push(std::move(j));
  }
  v["cpu_sets"] = std::move(sets);
  json::Value cores = json::Value::array();
  for (const auto& c : t.cores) {
    json::Value j;
    j["efficiency_class"] = c.efficiency_class;
    j["smt"] = c.smt;
    j["relative_performance"] = c.relative_performance;
    j["relative_efficiency"] = c.relative_efficiency;
    j["logical_count"] = c.logical_count;
    j["group_masks"] = masks_json(c.group_masks);
    cores.push(std::move(j));
  }
  v["cores"] = std::move(cores);
  json::Value caches = json::Value::array();
  for (const auto& c : t.caches) {
    json::Value j;
    j["level"] = c.level;
    j["type"] = to_string(c.kind);
    j["size_bytes"] = c.size_bytes;
    if (c.associativity == CACHE_FULLY_ASSOCIATIVE)
      j["associativity"] = "full";
    else
      j["associativity"] = c.associativity;
    j["line_size"] = c.line_size;
    j["logical_count"] = c.logical_count;
    j["group_masks"] = masks_json(c.group_masks);
    caches.push(std::move(j));
  }
  v["caches"] = std::move(caches);
  json::Value numa = json::Value::array();
  for (const auto& n : t.numa_nodes) {
    json::Value j;
    j["node"] = n.node_number;
    j["group_masks"] = masks_json(n.group_masks);
    numa.push(std::move(j));
  }
  v["numa_nodes"] = std::move(numa);
  json::Value pk = json::Value::array();
  for (const auto& p : t.packages) {
    json::Value j;
    j["group_masks"] = masks_json(p.group_masks);
    pk.push(std::move(j));
  }
  v["packages"] = std::move(pk);
  return v;
}

}  // namespace vi::runtime
