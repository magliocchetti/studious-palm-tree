#pragma once
// One-call probe of every vi_gpu_ext platform extension on this machine.
//
//   probe_gpu_ext(false): quick capability probe (seconds). DirectStorage uses a 32 MiB file / 1 pass,
//                         XeSS-SR context + presets without xessD3D12Init, no window is created.
//   probe_gpu_ext(true):  adds the benchmark parts: xessD3D12Init (kernel JIT, timed), 256 MiB x 3-pass
//                         DirectStorage throughput and the 600 + 600 frame pacing run (creates a
//                         visible, non-activating window).
//
// Output: {"schema", "benchmarks", "d3d12", "xess", "directstorage", "npu", "frame_pacing"?}
// Executables calling this must invoke VI_D3D12_AGILITY_SDK_EXPORTS() and vi_copy_runtime_dlls().
#include "vi/core/json.h"
#include "vi/gpu_ext/d3d12_context.h"
#include "vi/gpu_ext/dstorage_probe.h"
#include "vi/gpu_ext/frame_pacing.h"
#include "vi/gpu_ext/frame_stats.h"
#include "vi/gpu_ext/npu_probe.h"
#include "vi/gpu_ext/xess_probe.h"

namespace vi::gpu_ext {

json::Value probe_gpu_ext(bool run_benchmarks);

}  // namespace vi::gpu_ext
