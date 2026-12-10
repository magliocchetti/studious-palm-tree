#pragma once
// The renderer's own process policy (self_cpu_sets / self_qos / self_priority), i.e. what a game might do to
// itself. The defaults (none / default / normal) touch NOTHING, so an external policy applied by vi_tune's procctl
// is never overridden. Whatever was requested, the achieved state is read back through the vi_runtime getters and
// recorded in summary.json.
//   self_cpu_sets p|e|all -> SetProcessDefaultCpuSets(performance class | efficiency class | every CPU set)
//                           (classes from the OS EfficiencyClass, vi::runtime::system_topology())
//   self_qos high|eco     -> ProcessPowerThrottling execution speed (High = never throttle, Eco = always)
//   self_priority         -> SetPriorityClass(ABOVE_NORMAL_PRIORITY_CLASS | HIGH_PRIORITY_CLASS)
#include "vi/core/json.h"
#include "vi/refrender/settings.h"

namespace vi::refrender::detail {

// {"requested":{...}, "applied":{...: "unchanged" | "ok" | "win32 error N"}, "achieved":{...}}
vi::json::Value apply_self_policy(const Settings& s);

// Current process state through the vi_runtime getters (also used after the run).
vi::json::Value read_process_policy();

}  // namespace vi::refrender::detail
