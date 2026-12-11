// RCP/RSQRT replacements with the guest's MXCSR exception masks CLEARED.
//
// Why it matters (felixcloutier.com/x86/rcpps, /rcpss, /rsqrtps, /rsqrtss: "SIMD Floating-Point Exceptions: None";
// /divps: Overflow, Underflow, Invalid, Divide-by-Zero, Precision, Denormal; /sqrtps: Invalid, Precision, Denormal):
// the native instructions never fault, while the IEEE replacement divides. The replacement therefore saves MXCSR,
// runs under kTempMxcsr (all masked, DAZ+FTZ, RN) and restores MXCSR bit for bit.
//
// This test first verifies those statements against the REAL instructions on this CPU (native RCPPS/RSQRTPS/RCPSS/
// RSQRTSS with every exception unmasked on 0, denormal and negative inputs: no exception, no flag; native DIVPS 1/0:
// faults when ZM is unmasked, sets ZE when masked; native special-case results equal the model, ordinary results
// within the architectural 1.5*2^-12 relative error), then runs every replacement form with masks cleared under
// __try/__except (seh_helper.cpp): no exception, MXCSR unchanged, results equal the model.
#include <atomic>
#include <bit>
#include <cmath>

#include "patch_test_util.h"
#include "seh_helper.h"

using namespace pt;

namespace {

// ---- native probes ---------------------------------------------------------------------------------------------
struct alignas(16) Probe {
  uint32_t in[4];       // +0
  uint32_t out[4];      // +16
  uint32_t one[4];      // +32  1.0f (DIVPS dividend)
  uint32_t mxcsr_in;    // +48
  uint32_t mxcsr_out;   // +52
  uint32_t mxcsr_host;  // +56
  uint32_t pad;
};
static_assert(offsetof(Probe, mxcsr_in) == 48 && offsetof(Probe, mxcsr_host) == 56);

enum class NativeOp { Rcpps, Rsqrtps, Rcpss, Rsqrtss, Divps, LdmxcsrOnly };

// stmxcsr [rcx+56]; ldmxcsr [rcx+48]; movups xmm0,[rcx]; <op>; movups [rcx+16],xmm1; stmxcsr [rcx+52];
// ldmxcsr [rcx+56]; ret   (rcx = Probe*). Encoded with the Zydis encoder.
void emit_probe(Guest& g, NativeOp op) {
  const ZydisRegister RCX = ZYDIS_REGISTER_RCX;
  g.fn();
  g.ins(ZYDIS_MNEMONIC_STMXCSR, {M(RCX, 56, 4)});
  g.ins(ZYDIS_MNEMONIC_LDMXCSR, {M(RCX, 48, 4)});
  g.ins(ZYDIS_MNEMONIC_MOVUPS, {R(X(0)), M(RCX, 0, 16)});
  switch (op) {
    case NativeOp::Rcpps: g.ins(ZYDIS_MNEMONIC_RCPPS, {R(X(1)), R(X(0))}); break;
    case NativeOp::Rsqrtps: g.ins(ZYDIS_MNEMONIC_RSQRTPS, {R(X(1)), R(X(0))}); break;
    case NativeOp::Rcpss: g.ins(ZYDIS_MNEMONIC_RCPSS, {R(X(1)), R(X(0))}); break;
    case NativeOp::Rsqrtss: g.ins(ZYDIS_MNEMONIC_RSQRTSS, {R(X(1)), R(X(0))}); break;
    case NativeOp::Divps:
      g.ins(ZYDIS_MNEMONIC_MOVUPS, {R(X(1)), M(RCX, 32, 16)});
      g.ins(ZYDIS_MNEMONIC_DIVPS, {R(X(1)), R(X(0))});
      break;
    case NativeOp::LdmxcsrOnly: g.ins(ZYDIS_MNEMONIC_MOVAPS, {R(X(1)), R(X(0))}); break;
  }
  g.ins(ZYDIS_MNEMONIC_MOVUPS, {M(RCX, 16, 16), R(X(1))});
  g.ins(ZYDIS_MNEMONIC_STMXCSR, {M(RCX, 52, 4)});
  g.ins(ZYDIS_MNEMONIC_LDMXCSR, {M(RCX, 56, 4)});
  g.ret();
}

struct Natives {
  ExecBuffer buf{1 << 16};
  uint64_t fn[6] = {};
};

Natives& natives() {
  static std::unique_ptr<Natives> n;
  if (n) return *n;
  n = std::make_unique<Natives>();
  VI_REQUIRE(n->buf.valid());
  Guest g(reinterpret_cast<uint64_t>(n->buf.data()));
  for (int i = 0; i < 6; ++i) {
    emit_probe(g, static_cast<NativeOp>(i));
    n->fn[i] = g.fns.back();
  }
  VI_REQUIRE(n->buf.append(g.code, 16) == 0);
  VI_REQUIRE(n->buf.seal());
  return *n;
}

unsigned long run_native(NativeOp op, Probe& p) {
  auto fn = reinterpret_cast<void (*)(void*)>(natives().fn[static_cast<int>(op)]);
  return call_seh(fn, &p);
}

constexpr uint32_t kPosZero = 0x00000000, kNegZero = 0x80000000, kDenorm = 0x00000001, kNegDenorm = 0x807FFFFF,
                   kMinusOne = 0xBF800000, kMinusFour = 0xC0800000, kPosInf = 0x7F800000, kNegInf = 0xFF800000,
                   kQNaN = 0x7FC12345, kHuge = 0x7F000000,  // 2^127: 1/x = 2^-127 is tiny -> flushed to 0
                   kSNaN = 0x7F812345, kNegSNaN = 0xFF812345, kNegQNaN = 0xFFC00001;  // NaN payloads, both signs

// ---- VEH safety net for the replacements -----------------------------------------------------------------------
// A SIMD exception inside a trampoline cannot unwind cleanly (the trampoline has no unwind info and RSP is K bytes
// below the return address), so before frame-based SEH runs, this vectored handler records any floating-point
// exception raised in the patched image, masks all exceptions in the faulting context and lets the instruction
// re-execute. The test then fails on the recorded count instead of crashing.
struct VehNet {
  static inline uint64_t lo = 0, hi = 0;
  static inline std::atomic<int> hits{0};
  static inline std::atomic<unsigned long> last{0};
  PVOID h = nullptr;
  VehNet(uint64_t b, uint64_t e) {
    lo = b;
    hi = e;
    hits = 0;
    h = AddVectoredExceptionHandler(1, &handler);
  }
  ~VehNet() {
    if (h) RemoveVectoredExceptionHandler(h);
  }
  VehNet(const VehNet&) = delete;
  VehNet& operator=(const VehNet&) = delete;
  static LONG CALLBACK handler(EXCEPTION_POINTERS* ep) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    const uint64_t pc = reinterpret_cast<uint64_t>(ep->ExceptionRecord->ExceptionAddress);
    const bool fp = (code >= STATUS_FLOAT_DENORMAL_OPERAND && code <= STATUS_FLOAT_UNDERFLOW) ||
                    code == STATUS_FLOAT_MULTIPLE_FAULTS || code == STATUS_FLOAT_MULTIPLE_TRAPS;
    if (!fp || pc < lo || pc >= hi) return EXCEPTION_CONTINUE_SEARCH;
    ++hits;
    last = code;
    ep->ContextRecord->MxCsr |= kMxcsrAllMasked;
    ep->ContextRecord->FltSave.MxCsr |= kMxcsrAllMasked;
    return EXCEPTION_CONTINUE_EXECUTION;
  }
};

// ---- replacement image -------------------------------------------------------------------------------------------
enum class Form { RcpPs, RsqrtPs, RcpSs, RsqrtSs, VRcpPsX, VRcpPsY, VRsqrtPsY, VRcpSs, VRsqrtSs, Count };
constexpr const char* kForm[] = {"rcpps", "rsqrtps", "rcpss", "rsqrtss", "vrcpps.x", "vrcpps.y", "vrsqrtps.y",
                                 "vrcpss", "vrsqrtss"};

struct Repl {
  std::unique_ptr<Patched> p;
  uint64_t fn[static_cast<int>(Form::Count)] = {};
};

// dst = xmm1/ymm1, src = xmm0/ymm0, VEX scalar merge = xmm2.
Repl& repl() {
  static std::unique_ptr<Repl> r;
  if (r) return *r;
  r = std::make_unique<Repl>();
  r->p = make_patched();
  Guest g(r->p->base);
  for (int i = 0; i < static_cast<int>(Form::Count); ++i) {
    r->fn[i] = g.fn();
    switch (static_cast<Form>(i)) {
      case Form::RcpPs: g.ins(ZYDIS_MNEMONIC_RCPPS, {R(X(1)), R(X(0))}); break;
      case Form::RsqrtPs: g.ins(ZYDIS_MNEMONIC_RSQRTPS, {R(X(1)), R(X(0))}); break;
      case Form::RcpSs: g.ins(ZYDIS_MNEMONIC_RCPSS, {R(X(1)), R(X(0))}); break;
      case Form::RsqrtSs: g.ins(ZYDIS_MNEMONIC_RSQRTSS, {R(X(1)), R(X(0))}); break;
      case Form::VRcpPsX: g.ins(ZYDIS_MNEMONIC_VRCPPS, {R(X(1)), R(X(0))}); break;
      case Form::VRcpPsY: g.ins(ZYDIS_MNEMONIC_VRCPPS, {R(Y(1)), R(Y(0))}); break;
      case Form::VRsqrtPsY: g.ins(ZYDIS_MNEMONIC_VRSQRTPS, {R(Y(1)), R(Y(0))}); break;
      case Form::VRcpSs: g.ins(ZYDIS_MNEMONIC_VRCPSS, {R(X(1)), R(X(2)), R(X(0))}); break;
      case Form::VRsqrtSs: g.ins(ZYDIS_MNEMONIC_VRSQRTSS, {R(X(1)), R(X(2)), R(X(0))}); break;
      default: break;
    }
    g.nop5();
    g.ret();
  }
  finish(*r->p, g, PatchPolicy{});
  for (const auto& s : r->p->plan.sites) VI_REQUIRE(s.method == PatchMethod::Trampoline);
  return *r;
}

bool is_rsqrt(Form f) {
  return f == Form::RsqrtPs || f == Form::RsqrtSs || f == Form::VRsqrtPsY || f == Form::VRsqrtSs;
}
unsigned lanes_of(Form f) {
  switch (f) {
    case Form::RcpPs:
    case Form::RsqrtPs:
    case Form::VRcpPsX: return 4;
    case Form::VRcpPsY:
    case Form::VRsqrtPsY: return 8;
    default: return 1;
  }
}

// Runs every form with `mxcsr` (exception masks cleared) on `inputs` (8 lanes in ymm0). Returns the failures.
int run_forms_unmasked(uint32_t mxcsr, const uint32_t (&inputs)[8], const char* label) {
  Repl& r = repl();
  VehNet net(r.p->base, r.p->region + r.p->em.data_offset);
  int failures = 0;
  for (int i = 0; i < static_cast<int>(Form::Count); ++i) {
    const Form f = static_cast<Form>(i);
    CpuState in{}, out{};
    in.rflags = kRflagsFixed1;
    in.mxcsr = mxcsr;  // deliberately NOT sanitized: the exception masks are cleared
    for (unsigned l = 0; l < 8; ++l) set_lane32(in.ymm[0], l, inputs[l]);
    for (unsigned l = 0; l < 8; ++l) set_lane32(in.ymm[1], l, 0xDEAD0000u + l);
    for (unsigned l = 0; l < 8; ++l) set_lane32(in.ymm[2], l, 0x3F800000u + l);
    const unsigned long code = run_with_state_seh(&in, &out, r.p->code_at(r.fn[i]));
    bool ok = code == 0 && VehNet::hits == 0 && out.mxcsr == in.mxcsr && out.gpr[kRsp] == 0;
    for (unsigned l = 0; l < lanes_of(f); ++l) ok = ok && lane32(out.ymm[1], l) == model_rcp_bits(inputs[l], is_rsqrt(f));
    if (!ok) {
      ++failures;
      std::fprintf(stderr, "    %s %s: exception=0x%08lx veh_hits=%d mxcsr in=%04x out=%04x lane0=%08x model=%08x\n",
                   kForm[i], label, code, VehNet::hits.load(), in.mxcsr, out.mxcsr, lane32(out.ymm[1], 0),
                   model_rcp_bits(inputs[0], is_rsqrt(f)));
    }
  }
  std::printf("    %-34s %d forms, %d failures\n", label, static_cast<int>(Form::Count), failures);
  return failures;
}

}  // namespace

VI_TEST(native_rcp_rsqrt_raise_no_simd_exception_when_unmasked) {
  const uint32_t inputs[][4] = {{kPosZero, kNegZero, kDenorm, kNegDenorm},
                                {kMinusOne, kMinusFour, kNegZero, kDenorm},
                                {kPosInf, kNegInf, kQNaN, kHuge}};
  for (NativeOp op : {NativeOp::Rcpps, NativeOp::Rsqrtps, NativeOp::Rcpss, NativeOp::Rsqrtss}) {
    for (const auto& in4 : inputs) {
      Probe p{};
      std::memcpy(p.in, in4, sizeof p.in);
      p.mxcsr_in = 0;  // every exception unmasked, RN, no DAZ/FTZ
      const unsigned long code = run_native(op, p);
      VI_CHECK_EQ(code, 0ul);
      VI_CHECK_EQ(p.mxcsr_out, 0u);  // and no sticky flag either
    }
  }
}

VI_TEST(native_divps_faults_when_zm_unmasked_and_flags_when_masked) {
  Probe p{};
  for (auto& o : p.one) o = 0x3F800000u;  // 1.0f / 0.0f
  p.mxcsr_in = kMxcsrAllMasked & ~0x200u;  // ZM (bit 9) cleared
  const unsigned long code = run_native(NativeOp::Divps, p);
  std::printf("    native DIVPS 1/0 with ZM unmasked -> exception 0x%08lx\n", code);
  VI_CHECK(code != 0);
  Probe q{};
  for (auto& o : q.one) o = 0x3F800000u;
  q.mxcsr_in = kMxcsrAllMasked;
  VI_CHECK_EQ(run_native(NativeOp::Divps, q), 0ul);
  VI_CHECK((q.mxcsr_out & 0x4u) != 0);  // ZE sticky flag: what the replacement must hide from the guest
  VI_CHECK_EQ(q.out[0], kPosInf);
}

VI_TEST(native_special_cases_match_the_model_and_normals_are_within_bound) {
  // Special inputs: zeros, denormals (treated as 0), infinities, NaN, negatives for RSQRT, tiny results.
  const uint32_t special[] = {kPosZero, kNegZero, kDenorm, kNegDenorm, kPosInf, kNegInf, kQNaN, kHuge, kMinusOne,
                              kMinusFour, kSNaN, kNegSNaN, kNegQNaN};
  int compared = 0;
  for (NativeOp op : {NativeOp::Rcpps, NativeOp::Rsqrtps}) {
    const bool rsqrt = op == NativeOp::Rsqrtps;
    for (uint32_t x : special) {
      if (!rsqrt && (x == kMinusOne || x == kMinusFour)) continue;  // ordinary values for RCP
      if (rsqrt && x == kHuge) continue;                            // 1/sqrt(2^127) is an ordinary value
      Probe p{};
      for (auto& v : p.in) v = x;
      p.mxcsr_in = kMxcsrAllMasked;
      VI_REQUIRE(run_native(op, p) == 0);
      if (p.out[0] != model_rcp_bits(x, rsqrt))
        std::fprintf(stderr, "    %s(%08x): native %08x model %08x\n", rsqrt ? "rsqrt" : "rcp", x, p.out[0],
                     model_rcp_bits(x, rsqrt));
      VI_CHECK_EQ(p.out[0], model_rcp_bits(x, rsqrt));
      ++compared;
    }
  }
  // Ordinary values: native approximation within |rel err| <= 1.5 * 2^-12 of the IEEE result (Intel SDM RCPPS/RSQRTPS).
  Rng r(9);
  double worst = 0;
  for (int i = 0; i < 4000; ++i) {
    const bool rsqrt = i & 1;
    const uint32_t exp = 64 + r.below(124);  // keep 1/x and 1/sqrt(x) normal
    const uint32_t x = (exp << 23) | (r.u32() & 0x7FFFFF);
    Probe p{};
    for (auto& v : p.in) v = x;
    p.mxcsr_in = kMxcsrAllMasked;
    VI_REQUIRE(run_native(rsqrt ? NativeOp::Rsqrtps : NativeOp::Rcpps, p) == 0);
    const double m = std::bit_cast<float>(model_rcp_bits(x, rsqrt)), n = std::bit_cast<float>(p.out[0]);
    worst = std::max(worst, std::fabs(n - m) / std::fabs(m));
  }
  std::printf("    %d special inputs equal the model; worst native relative error %.3e (bound %.3e)\n", compared,
              worst, 1.5 / 4096.0);
  VI_CHECK(worst <= 1.5 / 4096.0 * (1.0 + 1e-6));  // + IEEE rounding of the model itself
}

VI_TEST(replacement_unmasked_zero_denormal_negative) {
  const uint32_t a[8] = {kPosZero, kNegZero, kDenorm, kNegDenorm, kMinusOne, kMinusFour, kNegZero, kDenorm};
  const uint32_t b[8] = {kDenorm, kMinusOne, kPosZero, kNegDenorm, kHuge, kQNaN, kNegInf, kMinusFour};
  int fails = 0;
  fails += run_forms_unmasked(0x0000, a, "MXCSR 0x0000 (all unmasked)");
  fails += run_forms_unmasked(0x0000, b, "MXCSR 0x0000, mixed specials");
  // Guest rounding/DAZ/FTZ must not leak into the result either (the replacement computes under kTempMxcsr).
  fails += run_forms_unmasked(0x4000 | 0x8000 | 0x40, a, "MXCSR RC=down FTZ DAZ, unmasked");
  fails += run_forms_unmasked(0x6000, b, "MXCSR RC=toward-zero, unmasked");
  VI_CHECK_EQ(fails, 0);
}

// Adversarial sweep: every defined MXCSR bit (0-15: flags, DAZ, all six masks, RC, FTZ) random, every lane of the
// source a special or random single (signed zeros, denormals, infinities, quiet/signalling NaNs of both signs,
// negatives, extremes), arithmetic RFLAGS random, for every replacement form. The complete output state must equal
// the model: destination lanes per the encoding's merge/zeroing rules, everything else (MXCSR included) unchanged,
// and no SIMD exception may be raised whatever the masks.
VI_TEST(replacement_random_mxcsr_masks_and_special_inputs) {
  Repl& r = repl();
  VehNet net(r.p->base, r.p->region + r.p->em.data_offset);
  Rng rng(0xADE5ADE5);
  int failures = 0, unmasked_states = 0;
  for (int it = 0; it < 4500; ++it) {
    const int i = it % static_cast<int>(Form::Count);
    const Form f = static_cast<Form>(i);
    CpuState in = random_state(rng, /*float_lanes=*/true), out{};
    in.mxcsr = rng.u32() & 0xFFFFu;  // NOT sanitized: masks random too (bits 16-31 are reserved, #GP)
    unmasked_states += (in.mxcsr & kMxcsrAllMasked) != kMxcsrAllMasked;
    const int hits_before = VehNet::hits.load();
    const unsigned long code = run_with_state_seh(&in, &out, r.p->code_at(r.fn[i]));
    CpuState want = expected_base(in);
    const bool vex = i >= static_cast<int>(Form::VRcpPsX);
    const unsigned lanes = lanes_of(f);
    for (unsigned l = 0; l < lanes; ++l)
      set_lane32(want.ymm[1], l, model_rcp_bits(lane32(in.ymm[0], l), is_rsqrt(f)));
    if (vex) {
      const bool scalar = f == Form::VRcpSs || f == Form::VRsqrtSs;
      for (unsigned l = lanes; l < 8; ++l) set_lane32(want.ymm[1], l, scalar && l < 4 ? lane32(in.ymm[2], l) : 0u);
    }
    std::string d = diff_state(out, want);
    if (code != 0 || VehNet::hits.load() != hits_before) d = "SIMD exception " + std::to_string(code) + " / VEH " + d;
    if (!d.empty() && ++failures <= 5)
      std::fprintf(stderr, "    %s mxcsr=%04x it=%d: %s\n", kForm[i], in.mxcsr, it, d.c_str());
  }
  std::printf("    %d random states (%d with an exception unmasked), %d failures\n", 4500, unmasked_states, failures);
  VI_CHECK(unmasked_states > 4000);
  VI_CHECK_EQ(failures, 0);
}

// MXCSR is restored bit for bit, including sticky flags that are set while their exception is unmasked. Loading such
// a value with LDMXCSR does not itself raise #XM on this CPU (verified natively first); SIMD exceptions are raised
// only by arithmetic that detects the condition.
VI_TEST(replacement_restores_sticky_flags_with_unmasked_exceptions) {
  Probe p{};
  p.mxcsr_in = 0x003F;  // all six flags set, all six exceptions unmasked
  VI_CHECK_EQ(run_native(NativeOp::LdmxcsrOnly, p), 0ul);
  VI_CHECK_EQ(p.mxcsr_out, 0x003Fu);
  const uint32_t a[8] = {kPosZero, kNegZero, kDenorm, kNegDenorm, kMinusOne, kMinusFour, kNegZero, kDenorm};
  VI_CHECK_EQ(run_forms_unmasked(0x003F, a, "MXCSR 0x003F (flags set, unmasked)"), 0);
}
