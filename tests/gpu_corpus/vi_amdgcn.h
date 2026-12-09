/* vi_amdgcn.h -- VI-NATIVE gfx1030 corpus shim (OpenCL C 2.0, included with clang -include).
 *
 * The corpus is compiled with -nogpulib: there are no ROCm device libraries and no libclc, so every
 * OpenCL *library* function (get_global_id, fma, barrier, atomic_add, mul_hi, min, ...) would stay
 * an unresolved call (STATE.md "Track B2"; docs/research/2026-12-09_phase1_research.json:888;
 * docs/research/PHASE1_RESEARCH_DIGEST.md:419).
 * Kernels therefore call ONLY the vi_* wrappers below, and each wrapper maps to a compiler builtin
 * or a plain language operation.
 *
 * Every builtin is a CANDIDATE. tools/gpu_corpus/build_corpus.py --probe compiles one tiny kernel
 * per builtin and passes -DVI_HAVE_<NAME>=1 only for the probes that passed. A wrapper whose macro
 * is missing is not defined; build_corpus.py drops every kernel that uses it and records the drop
 * in out/manifest.json. Nothing is dropped silently.
 *
 * Work-group size is always passed to the kernel as an explicit argument (lsx/lsy), so no kernel
 * depends on the dispatch packet pointer.
 */
#ifndef VI_AMDGCN_H
#define VI_AMDGCN_H

/* No implicit a*b+c fusion: the C++ references in ref/ evaluate each operation separately, and an
 * fma happens only where a kernel asks for vi_fmaf. build_corpus.py probes that this pragma works. */
#pragma OPENCL FP_CONTRACT OFF

/* ---- work-item / work-group ids ---------------------------------------------------------- */
#if defined(VI_HAVE_WORKITEM_ID_X)
static inline uint vi_local_id_x(void) { return __builtin_amdgcn_workitem_id_x(); }
#endif
#if defined(VI_HAVE_WORKITEM_ID_Y)
static inline uint vi_local_id_y(void) { return __builtin_amdgcn_workitem_id_y(); }
#endif
#if defined(VI_HAVE_WORKGROUP_ID_X)
static inline uint vi_group_id_x(void) { return __builtin_amdgcn_workgroup_id_x(); }
#endif
#if defined(VI_HAVE_WORKGROUP_ID_Y)
static inline uint vi_group_id_y(void) { return __builtin_amdgcn_workgroup_id_y(); }
#endif
#if defined(VI_HAVE_WORKITEM_ID_X) && defined(VI_HAVE_WORKGROUP_ID_X)
/* group_id * explicit local size + local id: the global-offset-free get_global_id(0). */
static inline uint vi_global_id_x(uint lsx) { return __builtin_amdgcn_workgroup_id_x() * lsx + __builtin_amdgcn_workitem_id_x(); }
#endif
#if defined(VI_HAVE_WORKITEM_ID_Y) && defined(VI_HAVE_WORKGROUP_ID_Y)
static inline uint vi_global_id_y(uint lsy) { return __builtin_amdgcn_workgroup_id_y() * lsy + __builtin_amdgcn_workitem_id_y(); }
#endif

/* ---- f32 math (IEEE single, no library) ------------------------------------------------- */
#if defined(VI_HAVE_FMAF)
static inline float vi_fmaf(float a, float b, float c) { return __builtin_fmaf(a, b, c); }
#endif
#if defined(VI_HAVE_FMINF)
static inline float vi_fminf(float a, float b) { return __builtin_fminf(a, b); }
#endif
#if defined(VI_HAVE_FMAXF)
static inline float vi_fmaxf(float a, float b) { return __builtin_fmaxf(a, b); }
#endif
#if defined(VI_HAVE_FLOORF)
static inline float vi_floorf(float a) { return __builtin_floorf(a); }
#endif
#if defined(VI_HAVE_FABSF)
static inline float vi_fabsf(float a) { return __builtin_fabsf(a); }
#endif
#if defined(VI_HAVE_COPYSIGNF)
static inline float vi_copysignf(float mag, float sgn) { return __builtin_copysignf(mag, sgn); }
#endif

/* ---- work-group barrier with LDS visibility ---------------------------------------------- */
#if defined(VI_HAVE_AMDGCN_FENCE) && defined(VI_HAVE_AMDGCN_S_BARRIER)
/* release fence, s_barrier, acquire fence (workgroup scope): what barrier(CLK_LOCAL_MEM_FENCE)
 * means, without the library. */
static inline void vi_barrier(void)
{
    __builtin_amdgcn_fence(__ATOMIC_RELEASE, "workgroup");
    __builtin_amdgcn_s_barrier();
    __builtin_amdgcn_fence(__ATOMIC_ACQUIRE, "workgroup");
}
#endif

/* ---- 32-bit global atomics only (no 64-bit LDS atomics: AtomicInt64OnGroupSharedSupported is
 * false on the target D3D12 device, config/hardware_profile.json:1127) ----------------------- */
#if defined(VI_HAVE_ATOMIC_FETCH_ADD)
static inline uint vi_atomic_add_u32(global uint* p, uint v) { return __atomic_fetch_add(p, v, __ATOMIC_RELAXED); }
#endif

/* ---- wave32 operations -------------------------------------------------------------------- */
#if defined(VI_HAVE_READFIRSTLANE)
static inline uint vi_readfirstlane_u32(uint v) { return (uint)__builtin_amdgcn_readfirstlane((int)v); }
#endif
#if defined(VI_HAVE_BALLOT_W32)
/* bit i = lane i is active and cond is true; inactive lanes contribute 0. */
static inline uint vi_ballot(bool cond) { return __builtin_amdgcn_ballot_w32(cond); }
#endif
#if defined(VI_HAVE_DS_BPERMUTE)
/* returns v from lane src_lane (0..31) of the same wave; the hardware takes a byte address. */
static inline uint vi_bpermute_u32(uint src_lane, uint v) { return (uint)__builtin_amdgcn_ds_bpermute((int)(src_lane << 2), (int)v); }
#endif

/* ---- f16 conversions (language casts under cl_khr_fp16; default rounding is to nearest even) */
#if defined(VI_HAVE_F16)
#pragma OPENCL EXTENSION cl_khr_fp16 : enable
static inline half vi_f32_to_f16(float f) { return (half)f; }
static inline float vi_f16_to_f32(half h) { return (float)h; }
#endif

#endif /* VI_AMDGCN_H */
