// Patch equivalence: for every replacement class, 1000 seeded random CPU states are run through the PATCHED guest
// code with the CPU-state harness, and the complete output state (GPRs, RFLAGS, MXCSR, all YMM bytes, memory) must
// equal the reference model applied to the input:
//   RCP/RSQRT (legacy + VEX, packed + scalar, register / [rbx+d] / [rsp+d] / [rip+d] sources): the IeeeDeterministic
//     model computed in C++ under _mm_setcsr(kTempMxcsr);
//   EXTRQ/INSERTQ immediate forms: the sse4a.h reference model (both quadwords);
//   CLZERO: the 64-byte line containing RAX is zero; CPUID: the emitted CPUID table (unknown leaf -> zeros);
//   RDTSC/RDTSCP: guest_tsc_model() on the raw TSC the replacement stored in PatchData::tsc_last_raw;
//   MONITORX/MWAITX/MOVNTSD/MOVNTSS inline rewrites: no effect / the scalar store.
#include "patch_test_util.h"

#include "vi/recomp/decoder.h"
#include "vi/recomp/sse4a.h"

using namespace pt;

namespace {

enum class Cls {
  RcpPs, RcpSs, RsqrtPs, RsqrtSs, VRcpPsX, VRcpPsY, VRcpSs, VRsqrtPsX, VRsqrtPsY, VRsqrtSs,
  Extrq, Insertq, Clzero, Cpuid, Rdtsc, Rdtscp, MonitorX, MwaitX, MovntSd, MovntSs, Count
};
constexpr const char* kClsName[] = {"rcpps", "rcpss", "rsqrtps", "rsqrtss", "vrcpps.x", "vrcpps.y", "vrcpss",
                                    "vrsqrtps.x", "vrsqrtps.y", "vrsqrtss", "extrq", "insertq", "clzero", "cpuid",
                                    "rdtsc", "rdtscp", "monitorx", "mwaitx", "movntsd", "movntss"};

enum class Src { Reg, MemRbx, MemRsp, MemRip };

struct Variant {
  Cls cls;
  uint64_t fn = 0, site = 0;
  unsigned dst = 0, src = 0, merge = 0;
  Src sk = Src::Reg;
  int32_t disp = 0;
  uint64_t rip_data = 0;
  unsigned len = 0, idx = 0;
};

constexpr size_t kMemBytes = 8192;
alignas(64) uint8_t g_mem[kMemBytes];

struct RcpShape {
  ZydisMnemonic mn;
  bool vex, packed, rsqrt, wide;
};
RcpShape shape(Cls c) {
  switch (c) {
    case Cls::RcpPs: return {ZYDIS_MNEMONIC_RCPPS, false, true, false, false};
    case Cls::RcpSs: return {ZYDIS_MNEMONIC_RCPSS, false, false, false, false};
    case Cls::RsqrtPs: return {ZYDIS_MNEMONIC_RSQRTPS, false, true, true, false};
    case Cls::RsqrtSs: return {ZYDIS_MNEMONIC_RSQRTSS, false, false, true, false};
    case Cls::VRcpPsX: return {ZYDIS_MNEMONIC_VRCPPS, true, true, false, false};
    case Cls::VRcpPsY: return {ZYDIS_MNEMONIC_VRCPPS, true, true, false, true};
    case Cls::VRcpSs: return {ZYDIS_MNEMONIC_VRCPSS, true, false, false, false};
    case Cls::VRsqrtPsX: return {ZYDIS_MNEMONIC_VRSQRTPS, true, true, true, false};
    case Cls::VRsqrtPsY: return {ZYDIS_MNEMONIC_VRSQRTPS, true, true, true, true};
    default: return {ZYDIS_MNEMONIC_VRSQRTSS, true, false, true, false};
  }
}
bool is_rcp(Cls c) { return static_cast<int>(c) <= static_cast<int>(Cls::VRsqrtSs); }

struct Suite {
  std::unique_ptr<Patched> p;
  std::vector<Variant> v;
  uint8_t rip_pool[32 * 4] = {};
};

// SSE4a encodings (AMD APM Vol. 4): EXTRQ xmm, imm8, imm8 = 66 [REX.B] 0F 78 /0 ib ib;
// INSERTQ xmm, xmm, imm8, imm8 = F2 [REX.R/.B] 0F 78 /r ib ib (first imm = length, second = index).
std::vector<uint8_t> enc_extrq(unsigned d, unsigned len, unsigned idx) {
  std::vector<uint8_t> b{0x66};
  if (d >= 8) b.push_back(0x41);
  b.insert(b.end(), {0x0F, 0x78, static_cast<uint8_t>(0xC0 | (d & 7)), static_cast<uint8_t>(len),
                     static_cast<uint8_t>(idx)});
  return b;
}
std::vector<uint8_t> enc_insertq(unsigned d, unsigned s, unsigned len, unsigned idx) {
  std::vector<uint8_t> b{0xF2};
  const uint8_t rex = static_cast<uint8_t>(0x40 | (d >= 8 ? 4 : 0) | (s >= 8 ? 1 : 0));
  if (rex != 0x40) b.push_back(rex);
  b.insert(b.end(), {0x0F, 0x78, static_cast<uint8_t>(0xC0 | ((d & 7) << 3) | (s & 7)), static_cast<uint8_t>(len),
                     static_cast<uint8_t>(idx)});
  return b;
}

Suite& suite() {
  static std::unique_ptr<Suite> s;
  if (s) return *s;
  s = std::make_unique<Suite>();
  s->p = make_patched();
  Guest g(s->p->base);
  Rng r(0x5EED0001);
  // RIP-relative constant pool (32-byte aligned, inside .text but outside every function).
  for (size_t i = 0; i < sizeof s->rip_pool; i += 4) {
    const uint32_t f = interesting_float(r);
    std::memcpy(s->rip_pool + i, &f, 4);
  }
  const uint64_t pool = g.data(s->rip_pool, sizeof s->rip_pool, 32);

  for (int ci = 0; ci <= static_cast<int>(Cls::VRsqrtSs); ++ci) {
    const Cls c = static_cast<Cls>(ci);
    const RcpShape sh = shape(c);
    auto V = [&](unsigned i) { return sh.wide ? Y(i) : X(i); };
    const uint16_t msz = sh.packed ? (sh.wide ? 32 : 16) : 4;
    for (int k = 0; k < 8; ++k) {
      Variant v{c};
      v.dst = r.below(16);
      v.src = k == 0 ? v.dst : r.below(16);  // variant 0: dst == src
      v.merge = r.below(16);
      v.sk = static_cast<Src>(k % 4);
      v.fn = g.fn();
      Op S = R(V(v.src));
      if (v.sk == Src::MemRbx) {
        v.disp = static_cast<int32_t>(r.below(32) * 32);
        S = M(ZYDIS_REGISTER_RBX, v.disp, msz);
      } else if (v.sk == Src::MemRsp) {
        // Home area [rsp+8, rsp+40) at entry = the harness frame's 32 bytes; 16-byte aligned for legacy m128.
        g.ins(sh.wide ? ZYDIS_MNEMONIC_VMOVUPS : ZYDIS_MNEMONIC_MOVUPS, {M(ZYDIS_REGISTER_RSP, 8, sh.wide ? 32 : 16), R(V(v.src))});
        S = M(ZYDIS_REGISTER_RSP, 8, msz);
      } else if (v.sk == Src::MemRip) {
        v.rip_data = pool + 32 * r.below(4);
        S = RIP(v.rip_data, msz);
      }
      v.site = g.pc();
      if (sh.vex && !sh.packed) g.ins(sh.mn, {R(X(v.dst)), R(X(v.merge)), S});
      else g.ins(sh.mn, {R(V(v.dst)), S});
      g.nop5();
      g.ret();
      s->v.push_back(v);
    }
  }
  // SSE4a immediate forms: edge (len, idx) pairs first, then random ones (incl. idx + len > 64, model-defined).
  const unsigned edges[][2] = {{0, 0}, {1, 0}, {1, 63}, {63, 1}, {8, 56}, {8, 60}, {0, 1}, {32, 32}, {16, 48}, {5, 7}};
  for (int ins = 0; ins < 2; ++ins)
    for (int k = 0; k < 128; ++k) {
      Variant v{ins ? Cls::Insertq : Cls::Extrq};
      if (k < static_cast<int>(std::size(edges))) {
        v.len = edges[k][0];
        v.idx = edges[k][1];
      } else {
        v.len = r.below(64);
        v.idx = r.below(64);
      }
      v.dst = r.below(16);
      v.src = k % 7 == 0 ? v.dst : r.below(16);
      v.fn = g.fn();
      v.site = g.pc();
      g.bytes(ins ? enc_insertq(v.dst, v.src, v.len, v.idx) : enc_extrq(v.dst, v.len, v.idx));
      g.nop5();
      g.ret();
      s->v.push_back(v);
    }
  auto simple = [&](Cls c, std::initializer_list<uint8_t> site_bytes) {
    Variant v{c};
    v.fn = g.fn();
    v.site = g.pc();
    g.bytes(site_bytes);
    g.nop5();
    g.ret();
    s->v.push_back(v);
  };
  simple(Cls::Clzero, {0x0F, 0x01, 0xFC});    // AMD APM Vol. 3: CLZERO = 0F 01 FC
  simple(Cls::Cpuid, {0x0F, 0xA2});           // Intel SDM Vol. 2A: CPUID = 0F A2
  simple(Cls::Rdtsc, {0x0F, 0x31});           // RDTSC = 0F 31
  simple(Cls::Rdtscp, {0x0F, 0x01, 0xF9});    // RDTSCP = 0F 01 F9
  simple(Cls::MonitorX, {0x0F, 0x01, 0xFA});  // AMD APM Vol. 3: MONITORX = 0F 01 FA
  simple(Cls::MwaitX, {0x0F, 0x01, 0xFB});    // MWAITX = 0F 01 FB
  for (int k = 0; k < 8; ++k)
    for (Cls c : {Cls::MovntSd, Cls::MovntSs}) {
      Variant v{c};
      v.src = r.below(16);
      v.disp = static_cast<int32_t>(r.below(64) * 8);
      v.fn = g.fn();
      v.site = g.pc();
      g.ins(c == Cls::MovntSd ? ZYDIS_MNEMONIC_MOVNTSD : ZYDIS_MNEMONIC_MOVNTSS,
            {M(ZYDIS_REGISTER_RBX, v.disp, c == Cls::MovntSd ? 8 : 4), R(X(v.src))});
      g.ret();
      s->v.push_back(v);
    }
  finish(*s->p, g, PatchPolicy{});
  return *s;
}

PatchMethod expected_method(Cls c) {
  switch (c) {
    case Cls::MonitorX:
    case Cls::MwaitX:
    case Cls::MovntSd:
    case Cls::MovntSs: return PatchMethod::InlineRewrite;
    default: return PatchMethod::Trampoline;
  }
}

// Expected output state of variant v for input `in` (memory effects applied to `mem`).
CpuState model(const Suite& s, const Variant& v, const CpuState& in, uint8_t* mem) {
  CpuState e = expected_base(in);
  if (is_rcp(v.cls)) {
    const RcpShape sh = shape(v.cls);
    uint8_t src[32];
    switch (v.sk) {
      case Src::Reg:
      case Src::MemRsp: std::memcpy(src, in.ymm[v.src], 32); break;
      case Src::MemRbx: std::memcpy(src, mem + v.disp, 32); break;
      case Src::MemRip:  // rip_data is a VA inside the guest code: the bytes embedded there
        std::memcpy(src, s.p->original.data() + (v.rip_data - s.p->base), 32);
        break;
    }
    const unsigned lanes = sh.packed ? (sh.wide ? 8u : 4u) : 1u;
    uint32_t res[8] = {};
    for (unsigned l = 0; l < lanes; ++l) res[l] = model_rcp_bits(lane32(src, l), sh.rsqrt);
    uint8_t* d = e.ymm[v.dst];
    if (!sh.vex) {
      for (unsigned l = 0; l < lanes; ++l) set_lane32(d, l, res[l]);
    } else if (sh.packed) {
      for (unsigned l = 0; l < 8; ++l) set_lane32(d, l, l < lanes ? res[l] : 0u);
    } else {
      set_lane32(d, 0, res[0]);
      for (unsigned l = 1; l < 4; ++l) set_lane32(d, l, lane32(in.ymm[v.merge], l));
      for (unsigned l = 4; l < 8; ++l) set_lane32(d, l, 0u);
    }
    return e;
  }
  switch (v.cls) {
    case Cls::Extrq:
    case Cls::Insertq: {
      sse4a::U128 d{}, sv{};
      std::memcpy(&d, in.ymm[v.dst], 16);
      std::memcpy(&sv, in.ymm[v.src], 16);
      const sse4a::U128 out = v.cls == Cls::Extrq ? sse4a::extrq(d, v.len, v.idx) : sse4a::insertq(d, sv, v.len, v.idx);
      std::memcpy(e.ymm[v.dst], &out, 16);
      break;
    }
    case Cls::Clzero: {
      const uint64_t line = in.gpr[kRax] & ~uint64_t{63};
      std::memset(mem + (line - reinterpret_cast<uint64_t>(g_mem)), 0, 64);
      break;
    }
    case Cls::Cpuid: {
      const uint32_t leaf = static_cast<uint32_t>(in.gpr[kRax]), sub = static_cast<uint32_t>(in.gpr[kRcx]);
      CpuidLeaf hit{};
      for (const auto& c : s.p->plan.cpuid_profile)
        if (c.leaf == leaf && (!c.match_subleaf || c.subleaf == sub)) {
          hit = c;
          break;
        }
      e.gpr[kRax] = hit.eax;
      e.gpr[kRbx] = hit.ebx;
      e.gpr[kRcx] = hit.ecx;
      e.gpr[kRdx] = hit.edx;
      break;
    }
    case Cls::MovntSd:
    case Cls::MovntSs: std::memcpy(mem + v.disp, in.ymm[v.src], v.cls == Cls::MovntSd ? 8 : 4); break;
    default: break;  // MONITORX / MWAITX: no architectural effect after the rewrite; RDTSC handled by the caller
  }
  return e;
}

void run_class(Cls c, uint64_t seed) {
  Suite& s = suite();
  std::vector<const Variant*> vs;
  for (const auto& v : s.v)
    if (v.cls == c) vs.push_back(&v);
  VI_REQUIRE(!vs.empty());
  // The patch must really be applied (otherwise e.g. a native CPUID could pass vacuously).
  for (const Variant* v : vs) {
    const PatchSite* site = s.p->site_at(v->site);
    VI_REQUIRE(site != nullptr);
    if (site->method != expected_method(c))
      std::fprintf(stderr, "    %s site %llx: method %s, reason: %s\n", kClsName[static_cast<int>(c)],
                   (unsigned long long)v->site, std::string(to_string(site->method)).c_str(), site->reason.c_str());
    VI_REQUIRE(site->method == expected_method(c));
  }
  // Pin to one processor for the TSC window check (correctness of the debug slot, not timing).
  const DWORD_PTR old_aff = SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR{1} << GetCurrentProcessorNumber());
  Rng r(seed);
  int mismatches = 0;
  alignas(64) static uint8_t want_mem[kMemBytes];
  for (int it = 0; it < 1000; ++it) {
    const Variant& v = *vs[static_cast<size_t>(it) % vs.size()];
    CpuState in = random_state(r, is_rcp(c));
    for (size_t i = 0; i < kMemBytes; i += 4) {
      const uint32_t f = interesting_float(r);
      std::memcpy(g_mem + i, &f, 4);
    }
    if (is_rcp(c) || c == Cls::MovntSd || c == Cls::MovntSs) in.gpr[kRbx] = reinterpret_cast<uint64_t>(g_mem);
    if (c == Cls::Clzero) in.gpr[kRax] = reinterpret_cast<uint64_t>(g_mem) + r.below(kMemBytes);
    if (c == Cls::Cpuid && !s.p->plan.cpuid_profile.empty() && r.chance(80)) {
      const CpuidLeaf& e = s.p->plan.cpuid_profile[r.below(static_cast<unsigned>(s.p->plan.cpuid_profile.size()))];
      in.gpr[kRax] = (in.gpr[kRax] & ~0xFFFFFFFFull) | e.leaf;
      if (r.chance(70)) in.gpr[kRcx] = (in.gpr[kRcx] & ~0xFFFFFFFFull) | e.subleaf;
    }
    if (c == Cls::Rdtsc || c == Cls::Rdtscp) {
      s.p->data->tsc_host_base = r.chance(50) ? 0 : r.next();
      s.p->data->tsc_guest_base = r.chance(50) ? 0 : r.next();
      s.p->data->tsc_mult = r.chance(30) ? kTscMultIdentity : r.next();
      s.p->data->tsc_aux = r.u32();
    }
    std::memcpy(want_mem, g_mem, kMemBytes);
    CpuState want = model(s, v, in, want_mem);
    CpuState out{};
    const uint64_t t0 = __rdtsc();
    run_with_state(in, out, s.p->code_at(v.fn));
    const uint64_t t1 = __rdtsc();
    if (c == Cls::Rdtsc || c == Cls::Rdtscp) {
      const uint64_t raw = s.p->data->tsc_last_raw;
      VI_CHECK(raw >= t0 && raw <= t1);  // the replacement really executed RDTSC(P) inside the call
      const uint64_t g = guest_tsc_model(raw, s.p->data->tsc_host_base, s.p->data->tsc_guest_base, s.p->data->tsc_mult);
      want.gpr[kRax] = g & 0xFFFFFFFFull;
      want.gpr[kRdx] = g >> 32;
      if (c == Cls::Rdtscp) want.gpr[kRcx] = s.p->data->tsc_aux;
    }
    std::string d = diff_state(out, want);
    if (d.empty() && std::memcmp(g_mem, want_mem, kMemBytes) != 0) d = "memory differs from the model";
    if (!d.empty() && ++mismatches <= 5)
      std::fprintf(stderr, "    %s it=%d fn=%llx: %s\n", kClsName[static_cast<int>(c)], it, (unsigned long long)v.fn,
                   d.c_str());
  }
  SetThreadAffinityMask(GetCurrentThread(), old_aff);
  std::printf("    %-10s %zu variants, 1000 random states, %d mismatches\n", kClsName[static_cast<int>(c)], vs.size(),
              mismatches);
  VI_CHECK_EQ(mismatches, 0);
}

}  // namespace

VI_TEST(patch_equiv_test_encodings_decode_as_intended) {
  Suite& s = suite();
  Decoder dec;
  for (const auto& v : s.v) {
    DecodedInsn d;
    VI_REQUIRE(dec.decode_at(s.p->img, v.site, d));
    switch (v.cls) {
      case Cls::Extrq:
      case Cls::Insertq:
        VI_CHECK(d.zi.mnemonic == (v.cls == Cls::Extrq ? ZYDIS_MNEMONIC_EXTRQ : ZYDIS_MNEMONIC_INSERTQ));
        VI_CHECK(d.ops[0].reg.value == X(v.dst));
        if (v.cls == Cls::Insertq) VI_CHECK(d.ops[1].reg.value == X(v.src));
        VI_CHECK(d.zi.raw.imm[0].value.u == v.len && d.zi.raw.imm[1].value.u == v.idx);
        break;
      case Cls::Clzero: VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_CLZERO); break;
      case Cls::Cpuid: VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_CPUID); break;
      case Cls::Rdtsc: VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_RDTSC); break;
      case Cls::Rdtscp: VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_RDTSCP); break;
      case Cls::MonitorX: VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_MONITORX); break;
      case Cls::MwaitX: VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_MWAITX); break;
      default: break;
    }
  }
  // Every site of the suite was planned as intended and the CPUID profile advertises the emulated SSE4a.
  const PatchCounts c = s.p->plan.counts();
  std::printf("    plan: %llu sites, %llu trampolines, %llu inline, %llu veh, %llu refused, region %llu bytes, "
              "%zu CPUID entries\n",
              (unsigned long long)c.sites, (unsigned long long)c.trampoline, (unsigned long long)c.inline_rewrite,
              (unsigned long long)c.veh_trap, (unsigned long long)c.refused,
              (unsigned long long)s.p->plan.region_bytes(), s.p->plan.cpuid_profile.size());
  VI_CHECK_EQ(c.sites, static_cast<uint64_t>(s.v.size()));
  VI_CHECK_EQ(c.refused, uint64_t{0});
  VI_CHECK(s.p->plan.sse4a_emulated);
  bool sse4a_bit = false;
  for (const auto& e : s.p->plan.cpuid_profile)
    if (e.leaf == 0x80000001u) sse4a_bit = (e.ecx >> 6) & 1u;
  VI_CHECK(sse4a_bit);
  // The host profile is the real CPUID: leaf 0 (max leaf + vendor string) must match __cpuid(0).
  int r0[4] = {};
  __cpuid(r0, 0);
  bool leaf0 = false;
  for (const auto& e : s.p->plan.cpuid_profile)
    if (e.leaf == 0 && !e.match_subleaf)
      leaf0 = e.eax == static_cast<uint32_t>(r0[0]) && e.ebx == static_cast<uint32_t>(r0[1]) &&
              e.ecx == static_cast<uint32_t>(r0[2]) && e.edx == static_cast<uint32_t>(r0[3]);
  VI_CHECK(leaf0);
}

VI_TEST(patch_equiv_rcpps) { run_class(Cls::RcpPs, 101); }
VI_TEST(patch_equiv_rcpss) { run_class(Cls::RcpSs, 102); }
VI_TEST(patch_equiv_rsqrtps) { run_class(Cls::RsqrtPs, 103); }
VI_TEST(patch_equiv_rsqrtss) { run_class(Cls::RsqrtSs, 104); }
VI_TEST(patch_equiv_vrcpps_xmm) { run_class(Cls::VRcpPsX, 105); }
VI_TEST(patch_equiv_vrcpps_ymm) { run_class(Cls::VRcpPsY, 106); }
VI_TEST(patch_equiv_vrcpss) { run_class(Cls::VRcpSs, 107); }
VI_TEST(patch_equiv_vrsqrtps_xmm) { run_class(Cls::VRsqrtPsX, 108); }
VI_TEST(patch_equiv_vrsqrtps_ymm) { run_class(Cls::VRsqrtPsY, 109); }
VI_TEST(patch_equiv_vrsqrtss) { run_class(Cls::VRsqrtSs, 110); }
VI_TEST(patch_equiv_extrq) { run_class(Cls::Extrq, 111); }
VI_TEST(patch_equiv_insertq) { run_class(Cls::Insertq, 112); }
VI_TEST(patch_equiv_clzero) { run_class(Cls::Clzero, 113); }
VI_TEST(patch_equiv_cpuid) { run_class(Cls::Cpuid, 114); }
VI_TEST(patch_equiv_rdtsc) { run_class(Cls::Rdtsc, 115); }
VI_TEST(patch_equiv_rdtscp) { run_class(Cls::Rdtscp, 116); }
VI_TEST(patch_equiv_monitorx) { run_class(Cls::MonitorX, 117); }
VI_TEST(patch_equiv_mwaitx) { run_class(Cls::MwaitX, 118); }
VI_TEST(patch_equiv_movntsd) { run_class(Cls::MovntSd, 119); }
VI_TEST(patch_equiv_movntss) { run_class(Cls::MovntSs, 120); }

// Policy JSON (the CLI's --policy) and an explicit CPUID profile: the patched CPUID answers from the policy's table
// verbatim (here an AMD vendor string on this Intel host), sub-leaf entries match only their sub-leaf, unknown
// leaves return zeros, and no SSE4a bit is added to a user-supplied profile.
VI_TEST(patch_equiv_policy_json_and_custom_cpuid_profile) {
  const char* text =
      "\xEF\xBB\xBF{\"rcp\": \"ieee-deterministic\", \"virtualize_cpuid\": true, \"rebase_tsc\": false, "
      "\"guest_tsc_hz\": \"0x8F0D1800\", \"allow_veh_traps\": false, \"guest_has_red_zone\": true, "
      "\"cpuid_profile\": [{\"leaf\": 0, \"eax\": 16, \"ebx\": \"0x68747541\", \"edx\": \"0x69746E65\", "
      "\"ecx\": \"0x444D4163\"}, {\"leaf\": 7, \"subleaf\": 1, \"match_subleaf\": true, \"eax\": 5}]}";
  auto p = policy_from_json_text(text);
  if (!p) std::fprintf(stderr, "    policy: %s\n", p.error().message.c_str());
  VI_REQUIRE(p.has_value());
  VI_CHECK(p->rcp == RcpPolicy::IeeeDeterministic && p->virtualize_cpuid && !p->rebase_tsc && !p->allow_veh_traps &&
           p->guest_has_red_zone);
  VI_CHECK_EQ(p->guest_tsc_hz, uint64_t{2400000000});
  VI_REQUIRE(p->cpuid_profile.size() == 2);
  // "AuthenticAMD" = EBX "Auth", EDX "enti", ECX "cAMD" (AMD APM Vol. 3, CPUID Fn0000_0000).
  const CpuidLeaf amd{0, 0, false, 16, 0x68747541u, 0x444D4163u, 0x69746E65u};
  VI_CHECK(p->cpuid_profile[0] == amd);
  VI_CHECK(p->cpuid_profile[1] == (CpuidLeaf{7, 1, true, 5, 0, 0, 0}));
  const char* bad[] = {
      "[]",                                                        // not an object
      "{\"bogus\": 1}",                                            // unknown key
      "{\"rcp\": \"amd-table\"}",                                  // policy deferred (no AMD hardware)
      "{\"guest_has_red_zone\": 1}",                               // wrong type
      "{\"guest_tsc_hz\": -1}",                                    // not unsigned
      "{\"cpuid_profile\": [{\"leaf\": 4294967296}]}",             // > 32 bits
      "{\"cpuid_profile\": [{\"leaf\": 0, \"esi\": 1}]}",          // unknown register
      "{\"virtualize_cpuid\": true, \"virtualize_cpuid\": false}",  // duplicate key (strict parser)
  };
  for (const char* b : bad) {
    auto r = policy_from_json_text(b);
    if (r) std::fprintf(stderr, "    accepted: %s\n", b);
    VI_CHECK(!r.has_value());
  }
  // Execute a CPUID patched with that profile.
  auto px = make_patched();
  Guest g(px->base);
  const uint64_t fn = g.fn();
  g.bytes({0x0F, 0xA2});  // CPUID
  g.nop5();
  g.ret();
  PatchPolicy run;
  run.cpuid_profile = p->cpuid_profile;
  finish(*px, g, run);
  VI_REQUIRE(px->plan.sites.size() == 1 && px->plan.sites[0].method == PatchMethod::Trampoline);
  VI_CHECK(px->plan.cpuid_profile == p->cpuid_profile);
  // The replacement still executes exactly one host CPUID, for its serializing effect (outputs overwritten).
  VI_REQUIRE(px->em.trampolines.size() == 1);
  const TrampolineInfo& t = px->em.trampolines[0];
  Decoder dec;
  int native_cpuids = 0;
  for (uint64_t at = t.begin + t.replacement_begin; at < t.begin + t.replacement_end;) {
    DecodedInsn di;
    VI_REQUIRE(dec.decode_full(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(at), 15), at, di));
    native_cpuids += di.zi.mnemonic == ZYDIS_MNEMONIC_CPUID;
    at += di.insn.length;
  }
  VI_CHECK_EQ(native_cpuids, 1);
  struct Q {
    uint32_t leaf, sub;
    CpuidLeaf want;
  };
  const Q qs[] = {{0, 0, amd}, {0, 77, amd}, {7, 1, {7, 1, true, 5, 0, 0, 0}}, {7, 0, {}}, {0x12345, 0, {}}};
  Rng r(0xC0DE);
  for (const Q& q : qs) {
    CpuState in = random_state(r, false), out{};
    in.gpr[kRax] = (in.gpr[kRax] & ~0xFFFFFFFFull) | q.leaf;  // CPUID reads EAX/ECX only
    in.gpr[kRcx] = (in.gpr[kRcx] & ~0xFFFFFFFFull) | q.sub;
    run_with_state(in, out, px->code_at(fn));
    CpuState want = expected_base(in);
    want.gpr[kRax] = q.want.eax;
    want.gpr[kRbx] = q.want.ebx;
    want.gpr[kRcx] = q.want.ecx;
    want.gpr[kRdx] = q.want.edx;
    const std::string d = diff_state(out, want);
    if (!d.empty()) std::fprintf(stderr, "    cpuid(%x,%u): %s\n", q.leaf, q.sub, d.c_str());
    VI_CHECK(d.empty());
  }
}

VI_TEST(patch_equiv_tsc_helpers) {
  VI_CHECK_EQ(tsc_mult_for(1000, 1000), kTscMultIdentity);
  VI_CHECK_EQ(tsc_mult_for(500, 1000), kTscMultIdentity / 2);
  VI_CHECK_EQ(tsc_mult_for(3000000000ull, 1000000000ull), 3 * kTscMultIdentity);
  VI_CHECK_EQ(tsc_mult_for(1, 0), uint64_t{0});
  VI_CHECK_EQ(guest_tsc_model(12345, 0, 0, kTscMultIdentity), uint64_t{12345});
  VI_CHECK_EQ(guest_tsc_model(1000, 1000, 77, kTscMultIdentity), uint64_t{77});
  VI_CHECK_EQ(guest_tsc_model(3000, 1000, 5, kTscMultIdentity / 2), uint64_t{1005});
}
