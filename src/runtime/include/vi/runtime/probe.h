#pragma once
// Machine probe: one JSON document describing the CPU side of the host.
//   {
//     "topology": to_json(system_topology()),
//     "cpuid":    to_json(host_isa()),
//     "memory":   GlobalMemoryStatusEx + GetSystemInfo + installed RAM + large-page availability,
//     "power":    GetSystemPowerStatus, active power scheme (GUID + friendly name), effective power mode
//                 (PowerRegisterForEffectivePowerModeNotifications, EFFECTIVE_POWER_MODE_V2),
//     "bench":    to_json(run_cpu_bench())   -- only when run_benchmarks (bounded to <= 45 s)
//   }
#include "vi/core/json.h"
#include "vi/runtime/cpu_bench.h"

namespace vi::runtime {

json::Value probe_memory();
json::Value probe_power();
json::Value probe_cpu(bool run_benchmarks);
json::Value probe_cpu(bool run_benchmarks, const CpuBenchConfig& bench_cfg);

}  // namespace vi::runtime
