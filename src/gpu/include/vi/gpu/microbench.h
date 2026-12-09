#pragma once
// GPU microbenchmarks on the direct queue, timed with GPU timestamp queries
// (ID3D12CommandQueue::GetTimestampFrequency). Bounded runtime: a wall-clock budget is checked between
// phases and every fence wait has a timeout. Results are measurements only; the reference (theoretical)
// numbers are fixed spec-sheet constants reported for context, nothing is derived from them.
#include <cstdint>

#include "vi/core/json.h"

namespace vi::gpu {

class Device;

struct MicrobenchOptions {
  uint64_t copy_bytes = 256ull << 20;  // per buffer (src and dst)
  uint32_t copy_reps = 8;
  uint32_t fma_groups = 4096;          // x 256 threads
  uint32_t fma_iterations = 256;       // loop trips per thread (x 128 FMA)
  uint32_t fma_reps = 5;
  uint32_t empty_dispatches = 2000;
  double time_budget_s = 20.0;
};

// {fp32_fma, copy_compute, copy_engine(CopyBufferRegion), empty_dispatch, reference, timestamp_frequency,
//  elapsed_s}. Throws only on device-level failure (GpuError); phase failures are recorded in the JSON.
vi::json::Value run_microbench(Device& dev, const MicrobenchOptions& options = {});

}  // namespace vi::gpu
