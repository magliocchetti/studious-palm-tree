// SEH wrappers for the patch tests. Kept in their own TU with plain C-style functions: __try/__except cannot
// appear in a function that needs C++ object unwinding (MSVC C2712).
#include "seh_helper.h"

#include <windows.h>

#include <immintrin.h>

namespace pt {

// After an exception escapes machine code that changed MXCSR (e.g. a probe that unmasked ZM), MXCSR is NOT
// restored by unwinding: reset it to the Windows x64 default (all exceptions masked, RN, no DAZ/FTZ).
static void reset_mxcsr() { _mm_setcsr(0x1F80); }

unsigned long run_with_state_seh(const vi::recomp::CpuState* in, vi::recomp::CpuState* out, const void* code) {
  __try {
    vi_recomp_run_with_state(in, out, code);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    reset_mxcsr();
    return GetExceptionCode();
  }
  return 0;
}

unsigned long call_seh(void (*fn)(void*), void* arg) {
  __try {
    fn(arg);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    reset_mxcsr();
    return GetExceptionCode();
  }
  return 0;
}

}  // namespace pt
