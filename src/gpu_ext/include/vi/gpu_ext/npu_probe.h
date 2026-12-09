#pragma once
// DXCore adapter enumeration (GPU + compute-only / ML accelerators such as the Intel AI Boost NPU of
// Lunar Lake). Enumeration only: nothing is executed on any adapter.
#include "vi/core/json.h"

namespace vi::gpu_ext {

// Output: {"factory", "lists": {attribute -> {count, luids}}, "workload_ml_npu": {...},
//          "adapters": [{luid, driver_description, hardware_id, is_hardware, is_integrated, memory...,
//                        attributes{...}, is_npu, npu_reason}], "npu_found", "npu": {...}|null}
json::Value probe_npu();

}  // namespace vi::gpu_ext
