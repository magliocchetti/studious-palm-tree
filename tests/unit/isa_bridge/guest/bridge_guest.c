/* B1 bridge guest: an ordinary release DLL whose exports exercise every replacement class of vi/recomp/patcher.h,
 * its imports (host allow-list, HLE registry, a never-resolved symbol), relocations and SEH.
 * Built with /O2 /GS- /NODEFAULTLIB /NOENTRY at a fixed preferred /BASE (tests/unit/isa_bridge/CMakeLists.txt), so
 * there is no CRT: intrinsics only. test_bridge_diff first checks through the vi_recomp scan that the compiler
 * really emitted the instructions named below, so these tests cannot pass vacuously.
 * bridge_guest_frames.asm adds hand-written functions with full prologs for the unwind tests. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <intrin.h>
#include <stdint.h>

int _fltused = 0; /* floating point without the CRT */

#define GA __declspec(dllexport) __declspec(noinline)

/* vi_hle_test.dll exists only as an import library (vi_hle_test.def): hle_add is provided by the HLE registry,
 * hle_missing never is, so calling it reaches the bridge's fail-loud stub. */
__declspec(dllimport) int64_t hle_add(int64_t a, int64_t b);
__declspec(dllimport) int64_t hle_missing(int64_t a);

/* ---- SSE4a: EXTRQ / INSERTQ, immediate (trampoline) and register (VEH) forms ---- */
GA uint64_t g_extrq_imm(uint64_t x) {
  return (uint64_t)_mm_cvtsi128_si64(_mm_extracti_si64(_mm_cvtsi64_si128((int64_t)x), 12, 4));
}
GA uint64_t g_extrq_reg(uint64_t x, uint64_t ctl) {
  return (uint64_t)_mm_cvtsi128_si64(_mm_extract_si64(_mm_cvtsi64_si128((int64_t)x), _mm_cvtsi64_si128((int64_t)ctl)));
}
GA uint64_t g_insertq_imm(uint64_t x, uint64_t y) {
  return (uint64_t)_mm_cvtsi128_si64(_mm_inserti_si64(_mm_cvtsi64_si128((int64_t)x), _mm_cvtsi64_si128((int64_t)y), 20, 8));
}
GA uint64_t g_insertq_reg(uint64_t x, uint64_t y, uint64_t ctl) {
  return (uint64_t)_mm_cvtsi128_si64(_mm_insert_si64(_mm_cvtsi64_si128((int64_t)x), _mm_set_epi64x((int64_t)ctl, (int64_t)y)));
}

/* ---- RCP / RSQRT: packed memory forms (`in` 16-byte aligned), scalar memory and register forms ---- */
GA void g_rcp_ps(const float* in, float* out) { _mm_storeu_ps(out, _mm_rcp_ps(_mm_load_ps(in))); }
GA void g_rsqrt_ps(const float* in, float* out) { _mm_storeu_ps(out, _mm_rsqrt_ps(_mm_load_ps(in))); }
GA void g_rcp_ss(const float* in, float* out) { _mm_store_ss(out, _mm_rcp_ss(_mm_load_ss(in))); }
GA void g_rsqrt_ss(float x, float* out) { _mm_store_ss(out, _mm_rsqrt_ss(_mm_set_ss(x))); }

/* ---- CPUID / RDTSC / RDTSCP ---- */
GA void g_cpuid(uint32_t leaf, uint32_t subleaf, uint32_t* out) { __cpuidex((int*)out, (int)leaf, (int)subleaf); }
GA uint64_t g_rdtsc(void) { return __rdtsc(); }
GA uint64_t g_rdtscp(uint32_t* aux) { return __rdtscp(aux); }

/* ---- imports ---- */
GA int64_t g_qpc(void) {
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return v.QuadPart;
}
GA int64_t g_hle_add(int64_t a, int64_t b) { return hle_add(a, b); }
GA int64_t g_hle_missing(int64_t a) { return hle_missing(a); }

/* RaiseException `depth` guest frames down (the addition after the call keeps every frame on the stack). */
GA int g_raise_nested(uint32_t code, int depth) {
  volatile int local = depth;
  if (depth > 0) return g_raise_nested(code, depth - 1) + local;
  RaiseException(code, 0, 0, NULL);
  return local;
}

/* ---- relocations: a pointer table in .rdata needs DIR64 fix-ups when the image moves ---- */
GA uint64_t g_add_one(uint64_t x) { return x + 1; }
static uint64_t (*const g_table[2])(uint64_t) = {g_extrq_imm, g_add_one};
GA uint64_t g_dispatch(uint32_t i, uint64_t x) { return g_table[i & 1](x); }

/* ---- SEH (__C_specific_handler from ntdll.dll, ntdll_seh.def) ---- */
/* RCPPS with a memory operand inside a __try scope: a fault in a trampoline would bypass this function's handler,
 * so the bridge must leave the site to the native instruction. */
GA int g_seh_rcp(const float* in, float* out) {
  int r = 0;
  __try {
    _mm_storeu_ps(out, _mm_rcp_ps(_mm_load_ps(in)));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    r = -1;
  }
  return r;
}
/* RDTSC inside a __try scope: its trampoline cannot fault, so it stays patched; the store faults in the guest. */
GA int64_t g_seh_rdtsc(volatile int64_t* p) {
  int64_t r;
  __try {
    r = (int64_t)__rdtsc();
    *p = r;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    r = -1;
  }
  return r;
}
static int filter_av(unsigned long code) {
  return code == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}
/* A filter funclet (scope HandlerAddress != EXCEPTION_EXECUTE_HANDLER). */
GA int g_seh_filter(volatile int* p) {
  __try {
    *p = 1;
    return 0;
  } __except (filter_av(GetExceptionCode())) {
    return -2;
  }
}
