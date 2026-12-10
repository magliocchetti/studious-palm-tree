#pragma once
// SEH wrappers (seh_helper.cpp): return the exception code (0 = no exception).
#include "vi/recomp/cpu_state.h"

namespace pt {

// vi_recomp_run_with_state under __try/__except. The harness keeps the code's frames on the thread stack with
// full unwind info for itself, so an exception raised directly by `code` unwinds to this handler.
unsigned long run_with_state_seh(const vi::recomp::CpuState* in, vi::recomp::CpuState* out, const void* code);

// fn(arg) under __try/__except (native-instruction probes that are expected to fault).
unsigned long call_seh(void (*fn)(void*), void* arg);

}  // namespace pt
