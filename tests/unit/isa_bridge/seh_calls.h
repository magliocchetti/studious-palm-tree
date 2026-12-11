#pragma once
// SEH wrappers for the bridge tests (seh_calls.cpp: plain functions, since __try/__except cannot appear in a
// function that needs C++ object unwinding, MSVC C2712).
#include <windows.h>

#include <cstdint>

namespace bt {

struct SehResult {
  uint32_t code = 0;         // 0: no exception
  uint64_t address = 0;      // ExceptionRecord->ExceptionAddress
  uint32_t nparams = 0;
  uint64_t params[4] = {};
  uint32_t mxcsr_after = 0;  // MXCSR when control is back in the caller (after the __except block, if any)
};

// fn(ctx) under __try/__except(EXCEPTION_EXECUTE_HANDLER).
SehResult seh_call(void (*fn)(void*), void* ctx);

// One virtual-unwind step from ctx->Rip: RtlLookupFunctionEntry + RtlVirtualUnwind (winnt.h:23902/23931), or the
// leaf rule (RIP = [RSP], RSP += 8; Microsoft Learn, "x64 exception handling", unwind procedure step 2) when no
// entry covers it. *had_entry tells which. False if the unwinder itself raised an exception.
bool unwind_one(CONTEXT* ctx, bool* had_entry);

}  // namespace bt
