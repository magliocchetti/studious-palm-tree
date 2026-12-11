#pragma once
// DXCore adapter enumeration (GPU + compute-only / ML accelerators such as the Intel AI Boost NPU of
// Lunar Lake). Enumeration only: nothing is executed on any adapter.
#include "vi/core/json.h"

namespace vi::gpu_ext {

// Output: {"factory", "factory_created", "npu_found", "npu": {...}|null, "lists": {attribute -> {count, luids}},
//          "workload_ml_npu": {...}, "adapter_count",
//          "adapters": [{luid, in_lists, driver_description, hardware_id_parts?, hardware_id?, driver_version?,
//                        is_hardware, is_integrated, is_detachable, *_memory, memory_budget_node0, attributes{...},
//                        is_npu, npu_reason, intel_ai_boost}]}
json::Value probe_npu();

}  // namespace vi::gpu_ext
