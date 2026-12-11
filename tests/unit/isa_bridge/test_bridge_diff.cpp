// test_bridge_diff: every computing export of bridge_guest with 1000 seeded inputs. Patched native == reference
// model (sse4a.h, the IeeeDeterministic model, the CPUID table, the TSC formula) == a VEH-only run of the unpatched
// image (SSE4a paths). The guest is first checked to really contain the instructions under test.
#include <windows.h>

#include <cstdio>
#include <map>

#include "bridge_test_util.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/compat.h"
#include "vi/recomp/decoder.h"
#include "vi/recomp/sse4a.h"
#include "vi/runtime/cpuid.h"

using namespace vi::isa_bridge;
namespace recomp = vi::recomp;
namespace sse4a = vi::recomp::sse4a;

namespace {

constexpr int kInputs = 1000;

using U1 = uint64_t (*)(uint64_t);
using U2 = uint64_t (*)(uint64_t, uint64_t);
using U3 = uint64_t (*)(uint64_t, uint64_t, uint64_t);
using Vec = void (*)(const float*, float*);
using ScalarReg = void (*)(float, float*);
using Cpuid = void (*)(uint32_t, uint32_t, uint32_t*);
using SaveCpuid = void (*)(uint32_t, uint32_t*, uint64_t*);
using Rdtsc = uint64_t (*)();
using Rdtscp = uint64_t (*)(uint32_t*);

template <class Fn>
Fn get(const GuestModule& m, const char* name) {
  Fn f = m.export_fn<Fn>(name);
  if (!f) {
    vi::test::report_failure(__FILE__, __LINE__, std::string("missing export ") + name);
    throw vi::test::Failure{};
  }
  return f;
}

GuestModule load(PatchMode mode) {
  static const HleRegistry hle = bt::standard_hle();
  LoadOptions o = bt::standard_options(&hle);
  o.mode = mode;
  return bt::load_or_fail(o);
}

// Random EXTRQ/INSERTQ register-form control: length in bits [5:0], index in bits [13:8] (sse4a.h).
uint64_t sse4a_ctl(bt::SplitMix64& g) {
  const uint64_t r = g.next();
  return (r & 0x3F) | (((r >> 8) & 0x3F) << 8);
}

}  // namespace

VI_TEST(bridge_guest_contains_every_instruction_under_test) {
  auto img = recomp::load_image_file(bt::kGuest);
  VI_REQUIRE(img.has_value());
  const recomp::Program prog = recomp::recover_cfg(*img);
  const recomp::ScanReport scan = recomp::scan_program(*img, prog, recomp::HostFeatures::detect());
  recomp::Decoder dec;
  std::map<std::string, int> seen;
  for (const auto& f : scan.findings) {
    recomp::DecodedInsn d;
    if (!dec.decode_at(*img, f.address, d)) continue;
    std::string k(d.insn.mnemonic_text());
    if (d.zi.mnemonic == ZYDIS_MNEMONIC_EXTRQ || d.zi.mnemonic == ZYDIS_MNEMONIC_INSERTQ)
      k += d.zi.raw.imm[0].size == 8 ? "/imm" : "/reg";
    bool mem = false;
    for (ZyanU8 i = 0; i < d.zi.operand_count_visible; ++i) mem |= d.ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY;
    if (d.zi.mnemonic == ZYDIS_MNEMONIC_RCPPS || d.zi.mnemonic == ZYDIS_MNEMONIC_RCPSS) k += mem ? "/mem" : "/reg";
    ++seen[k];
  }
  for (const char* k : {"extrq/imm", "extrq/reg", "insertq/imm", "insertq/reg", "rcpps/mem", "rcpss/mem", "rsqrtps",
                        "rsqrtss", "cpuid", "rdtsc", "rdtscp"}) {
    if (!seen.count(k)) std::printf("  missing: %s\n", k);
    VI_CHECK(seen.count(k) == 1);
  }
}

VI_TEST(bridge_sse4a_matches_model_and_veh_only_run) {
  GuestModule p = load(PatchMode::Patch);
  GuestModule v = load(PatchMode::VehOnly);
  // Immediate forms are trampolined, register forms trapped (patcher.h methods).
  const auto& by_kind = p.plan().counts().by_kind;
  VI_CHECK(by_kind.count("extrq/trampoline") && by_kind.at("extrq/trampoline") >= 2);  // g_extrq_imm, gf_frame_extrq
  VI_CHECK(by_kind.count("insertq/trampoline") && by_kind.at("insertq/trampoline") >= 1);
  VI_CHECK(by_kind.count("extrq/veh-trap") && by_kind.count("insertq/veh-trap"));
  VI_CHECK(!v.veh_sites().empty());
  const uint64_t emulated_before = sse4a::VehBridge::emulated_count();
  bt::SplitMix64 g{0xB1D1FF01};
  for (int i = 0; i < kInputs; ++i) {
    const uint64_t x = g.next(), y = g.next(), c = sse4a_ctl(g);
    for (const GuestModule* m : {&p, &v}) {
      VI_CHECK_EQ(get<U1>(*m, "g_extrq_imm")(x), sse4a::extrq({x, 0}, 12, 4).lo);
      VI_CHECK_EQ(get<U2>(*m, "g_extrq_reg")(x, c), sse4a::extrq_reg({x, 0}, {c, 0}).lo);
      VI_CHECK_EQ(get<U2>(*m, "g_insertq_imm")(x, y), sse4a::insertq({x, 0}, {y, 0}, 20, 8).lo);
      VI_CHECK_EQ(get<U3>(*m, "g_insertq_reg")(x, y, c), sse4a::insertq_reg({x, 0}, {y, c}).lo);
      VI_CHECK_EQ(get<U1>(*m, "gf_frame_extrq")(x), 2 * sse4a::extrq({x, 0}, 16, 8).lo + 1);
      VI_CHECK_EQ(get<U2>(*m, "g_dispatch")(0, x), sse4a::extrq({x, 0}, 12, 4).lo);
      VI_CHECK_EQ(get<U2>(*m, "g_dispatch")(1, x), x + 1);
    }
  }
  // VEH-only: all 5 SSE4a functions trap per input (g_dispatch(0) too); patched: only the register forms.
  VI_CHECK(sse4a::VehBridge::emulated_count() - emulated_before >= uint64_t{kInputs} * 8);
}

VI_TEST(bridge_rcp_rsqrt_match_ieee_deterministic_model) {
  GuestModule p = load(PatchMode::Patch);
  const Vec rcp_ps = get<Vec>(p, "g_rcp_ps"), rsqrt_ps = get<Vec>(p, "g_rsqrt_ps"), rcp_ss = get<Vec>(p, "g_rcp_ss"),
            frame_rcp = get<Vec>(p, "gf_frame_rcp");
  const ScalarReg rsqrt_ss = get<ScalarReg>(p, "g_rsqrt_ss");
  bt::SplitMix64 g{0xB1D1FF02};
  alignas(16) float in[4];
  float out[4];
  for (int i = 0; i < kInputs; ++i) {
    for (float& f : in) f = bt::interesting_float(g);
    const __m128 x = _mm_load_ps(in);
    alignas(16) float rcp[4], rsq[4];
    _mm_store_ps(rcp, bt::model_rcp(x, false));
    _mm_store_ps(rsq, bt::model_rcp(x, true));
    // Guest MXCSR: random RC/DAZ/FTZ/sticky flags, all exceptions masked. It must come back bit for bit.
    const uint64_t r = g.next();
    const unsigned guest_mxcsr = 0x1F80u | static_cast<unsigned>(r & 0x3F) | static_cast<unsigned>(r & 0x6040) |
                                 static_cast<unsigned>(r & 0x8000);
    auto check_vec = [&](Vec fn, const float* expect, int lanes) {
      for (float& o : out) o = 0;
      _mm_setcsr(guest_mxcsr);
      fn(in, out);
      const unsigned after = _mm_getcsr();
      _mm_setcsr(0x1F80);
      VI_CHECK_EQ(after, guest_mxcsr);
      for (int l = 0; l < lanes; ++l) VI_CHECK_EQ(bt::bits(out[l]), bt::bits(expect[l]));
    };
    check_vec(rcp_ps, rcp, 4);
    check_vec(rsqrt_ps, rsq, 4);
    check_vec(frame_rcp, rcp, 4);
    check_vec(rcp_ss, rcp, 1);
    _mm_setcsr(guest_mxcsr);
    rsqrt_ss(in[0], out);
    const unsigned after = _mm_getcsr();
    _mm_setcsr(0x1F80);
    VI_CHECK_EQ(after, guest_mxcsr);
    VI_CHECK_EQ(bt::bits(out[0]), bt::bits(rsq[0]));
  }
}

VI_TEST(bridge_cpuid_answers_from_the_profile_table) {
  GuestModule p = load(PatchMode::Patch);
  const auto& prof = p.plan().cpuid_profile;
  VI_REQUIRE(!prof.empty());
  const Cpuid cpuid = get<Cpuid>(p, "g_cpuid");
  const SaveCpuid save_cpuid = get<SaveCpuid>(p, "gf_save_cpuid");
  auto model = [&](uint32_t leaf, uint32_t sub) {
    for (const auto& e : prof)
      if (e.leaf == leaf && (!e.match_subleaf || e.subleaf == sub)) return std::array<uint32_t, 4>{e.eax, e.ebx, e.ecx, e.edx};
    return std::array<uint32_t, 4>{};
  };
  std::vector<uint32_t> leaves;
  for (const auto& e : prof) leaves.push_back(e.leaf);
  for (uint32_t l : {0x40000000u, 0x40000001u, 0x40000010u, 0x8FFFFFFFu, 0x12345678u}) leaves.push_back(l);
  bt::SplitMix64 g{0xB1D1FF03};
  for (int i = 0; i < kInputs; ++i) {
    const uint32_t leaf = leaves[g.next() % leaves.size()];
    const uint32_t sub = static_cast<uint32_t>(g.next() % 4 == 0 ? g.next() : g.next() % 8);
    uint32_t out[4] = {};
    cpuid(leaf, sub, out);
    const auto want = model(leaf, sub);
    for (int r = 0; r < 4; ++r) VI_CHECK_EQ(out[r], want[r]);
    uint64_t tsc = 0;
    save_cpuid(leaf, out, &tsc);
    const auto want0 = model(leaf, 0);
    for (int r = 0; r < 4; ++r) VI_CHECK_EQ(out[r], want0[r]);
  }
  // Hypervisor leaves are answered consistently: the default profile describes the bare CPU.
  const CpuidReport rep = p.cpuid_report();
  std::printf("  host CPUID.1:ECX[31] (hypervisor present) = %d; default profile hides it = %d\n",
              rep.host_hypervisor_bit ? 1 : 0, rep.hypervisor_hidden ? 1 : 0);
  VI_CHECK(rep.hypervisor_hidden);
  uint32_t l1[4], hv[4];
  cpuid(1, 0, l1);
  cpuid(0x40000000u, 0, hv);
  VI_CHECK_EQ(l1[2] >> 31, 0u);
  VI_CHECK(hv[0] == 0 && hv[1] == 0 && hv[2] == 0 && hv[3] == 0);
  VI_CHECK_EQ((vi::runtime::cpuid(1).ecx >> 31) & 1u, rep.host_hypervisor_bit ? 1u : 0u);
  // SSE4a is emulated, so the profile advertises it (CPUID Fn8000_0001_ECX[6], AMD APM Vol. 3 Appendix E).
  uint32_t e1[4];
  cpuid(0x80000001u, 0, e1);
  VI_CHECK((e1[2] >> 6) & 1u);
}

VI_TEST(bridge_tsc_follows_the_rebasing_formula) {
  GuestModule p = load(PatchMode::Patch);
  recomp::PatchData* pd = p.patch_data();
  VI_REQUIRE(pd != nullptr);
  VI_CHECK_EQ(pd->tsc_mult, recomp::kTscMultIdentity);
  const Rdtsc rdtsc = get<Rdtsc>(p, "g_rdtsc");
  const Rdtscp rdtscp = get<Rdtscp>(p, "g_rdtscp");
  const SaveCpuid save_cpuid = get<SaveCpuid>(p, "gf_save_cpuid");
  auto model = [&] { return recomp::guest_tsc_model(pd->tsc_last_raw, pd->tsc_host_base, pd->tsc_guest_base, pd->tsc_mult); };
  for (int i = 0; i < kInputs; ++i) {
    VI_CHECK_EQ(rdtsc(), model());
    uint32_t aux = 0xFFFFFFFFu;
    VI_CHECK_EQ(rdtscp(&aux), model());
    VI_CHECK_EQ(aux, pd->tsc_aux);
    uint32_t regs[4];
    uint64_t tsc = 0;
    save_cpuid(0, regs, &tsc);
    VI_CHECK_EQ(tsc, model());
  }
  // A guest TSC at another rate: the loader measured the host rate and wrote guest/host in 32.32 fixed point. 1 MHz
  // is only meant as "slower than the host TSC" *(unverified: the host rate is not in config/hardware_profile.json)*.
  static const HleRegistry hle = bt::standard_hle();
  LoadOptions slow = bt::standard_options(&hle);
  slow.policy.guest_tsc_hz = 1'000'000;
  GuestModule s = bt::load_or_fail(slow);
  recomp::PatchData* sd = s.patch_data();
  VI_REQUIRE(sd != nullptr);
  VI_CHECK(sd->tsc_mult > 0 && sd->tsc_mult < recomp::kTscMultIdentity);
  const Rdtsc slow_rdtsc = get<Rdtsc>(s, "g_rdtsc");
  for (int i = 0; i < kInputs; ++i)
    VI_CHECK_EQ(slow_rdtsc(), recomp::guest_tsc_model(sd->tsc_last_raw, sd->tsc_host_base, sd->tsc_guest_base, sd->tsc_mult));
}

VI_TEST(bridge_import_exports_compute) {
  GuestModule p = load(PatchMode::Patch);
  using Add = int64_t (*)(int64_t, int64_t);
  using Qpc = int64_t (*)();
  const Add add = get<Add>(p, "g_hle_add");
  bt::SplitMix64 g{0xB1D1FF04};
  for (int i = 0; i < kInputs; ++i) {
    const auto a = static_cast<int64_t>(g.next()), b = static_cast<int64_t>(g.next());
    VI_CHECK_EQ(add(a, b), static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b)));
  }
  LARGE_INTEGER before{};
  QueryPerformanceCounter(&before);
  VI_CHECK(get<Qpc>(p, "g_qpc")() >= before.QuadPart);
}
