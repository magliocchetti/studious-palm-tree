#include "self_policy.h"

#include <windows.h>

#include <string>
#include <vector>

#include "vi/runtime/thread_policy.h"
#include "vi/runtime/topology.h"

namespace vi::refrender::detail {

namespace {

using vi::json::Value;

std::string result_text(bool ok, uint32_t err) { return ok ? "ok" : "win32 error " + std::to_string(err); }

Value id_array(const std::vector<uint32_t>& ids) {
  Value a = Value::array();
  for (uint32_t id : ids) a.push(id);
  return a;
}

const char* priority_name(uint32_t pc) {
  switch (pc) {
    case NORMAL_PRIORITY_CLASS: return "normal";
    case ABOVE_NORMAL_PRIORITY_CLASS: return "above_normal";
    case HIGH_PRIORITY_CLASS: return "high";
    case BELOW_NORMAL_PRIORITY_CLASS: return "below_normal";
    case IDLE_PRIORITY_CLASS: return "idle";
    case REALTIME_PRIORITY_CLASS: return "realtime";
    default: return "other";
  }
}

}  // namespace

Value read_process_policy() {
  Value a = Value::object();
  uint32_t err = 0;
  if (auto sets = vi::runtime::get_process_default_cpu_sets(nullptr, &err)) a["default_cpu_sets"] = id_array(*sets);
  else a["default_cpu_sets"] = "win32 error " + std::to_string(err);
  if (auto pt = vi::runtime::get_process_power_throttling(nullptr, &err)) {
    Value p = Value::object();
    p["control_mask"] = pt->control_mask;
    p["state_mask"] = pt->state_mask;
    a["power_throttling"] = std::move(p);
  } else {
    a["power_throttling"] = "win32 error " + std::to_string(err);
  }
  if (auto pc = vi::runtime::get_priority_class(nullptr, &err)) {
    a["priority_class"] = *pc;
    a["priority_class_name"] = priority_name(*pc);
  } else {
    a["priority_class"] = "win32 error " + std::to_string(err);
  }
  return a;
}

Value apply_self_policy(const Settings& s) {
  Value out = Value::object();
  const std::string& cpu = s.text("self_cpu_sets");
  const std::string& qos = s.text("self_qos");
  const std::string& prio = s.text("self_priority");
  {
    Value r = Value::object();
    r["self_cpu_sets"] = cpu;
    r["self_qos"] = qos;
    r["self_priority"] = prio;
    out["requested"] = std::move(r);
  }
  Value applied = Value::object();
  if (cpu == "none") {
    applied["self_cpu_sets"] = "unchanged";
  } else {
    const vi::runtime::Topology& topo = vi::runtime::system_topology();
    std::vector<uint32_t> ids;
    if (cpu == "p") ids = topo.performance_class().cpu_set_ids;
    else if (cpu == "e") ids = topo.efficiency_class().cpu_set_ids;
    else
      for (const vi::runtime::CpuSet& c : topo.cpu_sets) ids.push_back(c.id);
    uint32_t err = 0;
    const bool ok = vi::runtime::set_process_default_cpu_sets(ids, nullptr, &err);
    applied["self_cpu_sets"] = result_text(ok, err);
    applied["self_cpu_set_ids"] = id_array(ids);
  }
  if (qos == "default") {
    applied["self_qos"] = "unchanged";
  } else {
    vi::runtime::ProcessPowerPolicy p;
    p.execution_speed = qos == "high" ? vi::runtime::QosLevel::High : vi::runtime::QosLevel::Eco;
    p.timer_resolution = vi::runtime::TimerResolutionPolicy::SystemManaged;
    uint32_t err = 0;
    const bool ok = vi::runtime::set_process_power_throttling(nullptr, p, &err);
    applied["self_qos"] = result_text(ok, err);
  }
  if (prio == "normal") {
    applied["self_priority"] = "unchanged";
  } else {
    const uint32_t pc = prio == "high" ? HIGH_PRIORITY_CLASS : ABOVE_NORMAL_PRIORITY_CLASS;
    uint32_t err = 0;
    const bool ok = vi::runtime::set_priority_class(pc, nullptr, &err);
    applied["self_priority"] = result_text(ok, err);
  }
  out["applied"] = std::move(applied);
  out["achieved"] = read_process_policy();
  return out;
}

}  // namespace vi::refrender::detail
