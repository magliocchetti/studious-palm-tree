#pragma once
// One-call GPU probe for tools (e.g. hw_probe). Creates its own Device (DeviceOptions::from_env()).
// The calling executable must invoke VI_D3D12_AGILITY_SDK_EXPORTS() and vi_copy_runtime_dlls() so the
// Agility runtime can be selected; the "runtime" section reports what actually loaded.
#include "vi/core/json.h"

namespace vi::gpu {

// Returns {runtime, adapter, caps, uma_strategy, shader_model_verification, pso_cache_selftest,
// microbench?}. Never throws: on failure returns {"ok": false, "error": "..."} plus whatever sections
// were completed.
vi::json::Value probe_gpu(bool run_benchmarks);

}  // namespace vi::gpu
