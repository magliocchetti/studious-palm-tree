#include "seh_calls.h"

#include <immintrin.h>

namespace bt {

static int capture(EXCEPTION_POINTERS* ep, SehResult* r) {
  const EXCEPTION_RECORD* er = ep->ExceptionRecord;
  r->code = er->ExceptionCode;
  r->address = reinterpret_cast<uint64_t>(er->ExceptionAddress);
  r->nparams = er->NumberParameters;
  for (DWORD i = 0; i < er->NumberParameters && i < 4; ++i) r->params[i] = er->ExceptionInformation[i];
  return EXCEPTION_EXECUTE_HANDLER;
}

SehResult seh_call(void (*fn)(void*), void* ctx) {
  SehResult r;
  __try {
    fn(ctx);
  } __except (capture(GetExceptionInformation(), &r)) {
  }
  r.mxcsr_after = _mm_getcsr();
  return r;
}

bool unwind_one(CONTEXT* ctx, bool* had_entry) {
  __try {
    DWORD64 image_base = 0;
    PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx->Rip, &image_base, nullptr);
    *had_entry = fe != nullptr;
    if (!fe) {
      ctx->Rip = *reinterpret_cast<const DWORD64*>(ctx->Rsp);
      ctx->Rsp += 8;
      return true;
    }
    PVOID handler_data = nullptr;
    DWORD64 establisher = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, ctx->Rip, fe, ctx, &handler_data, &establisher, nullptr);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
  return true;
}

}  // namespace bt
