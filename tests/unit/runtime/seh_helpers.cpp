// Structured-exception probes, isolated in their own translation unit: __try/__except cannot share a function with
// C++ objects that need unwinding, and keeping them in plain extern "C" functions keeps the SEH frames trivial.
#include <windows.h>

#include <cstdint>

extern "C" unsigned long vi_test_try_write_u32(volatile uint32_t* p, uint32_t v) {
  unsigned long code = 0;
  __try {
    *p = v;
  } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
  }
  return code;
}

extern "C" unsigned long vi_test_try_read_u32(const volatile uint32_t* p, uint32_t* out) {
  unsigned long code = 0;
  __try {
    *out = *p;
  } __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
  }
  return code;
}

// Target for rel32 trampoline tests: must be a real function body in this image.
extern "C" __declspec(noinline) int vi_test_return_seven() { return 7; }
