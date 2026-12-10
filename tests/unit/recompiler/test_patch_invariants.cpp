// Patch invariants: whatever the original instruction does not write must come out of the patched code exactly as
// it went in — RFLAGS, the full MXCSR (sticky flags included), RSP, every untouched GPR, every untouched YMM register
// and the upper YMM halves a legacy-encoded instruction preserves. Checked dynamically with random states for the
// default (Win64) policy and for a red-zone guest whose code keeps live data in [rsp-128, rsp) across the site,
// and statically by decoding every emitted trampoline: RSP is constant between prolog and epilog, nothing is
// written below RSP (or into the red zone), TrampolineInfo points at the real prolog/epilog instructions, and
// flag-writing instructions appear only inside a PUSHFQ/POPFQ pair.
#include "patch_test_util.h"

#include "vi/recomp/decoder.h"

using namespace pt;

namespace {

enum class Cls { RcpPs, RcpPsMemRsp, RsqrtSs, VRcpPsY, VRsqrtSs, Extrq, Insertq, Clzero, Cpuid, Rdtsc, Rdtscp,
                 MonitorX, MwaitX, MovntSd };
constexpr const char* kName[] = {"rcpps", "rcpps[rsp]", "rsqrtss", "vrcpps.y", "vrsqrtss", "extrq", "insertq",
                                 "clzero", "cpuid", "rdtsc", "rdtscp", "monitorx", "mwaitx", "movntsd"};
constexpr int kClasses = 14;

struct Variant {
  Cls cls;
  uint64_t fn = 0, site = 0;
  unsigned dst = 0;
};

alignas(64) uint8_t g_mem[4096];

// The red-zone image surrounds each site with stores of YMM12-15 into [rsp-128, rsp) and reloads them afterwards:
// if the patched site writes anywhere in the red zone, YMM12-15 come back changed. Site registers stay in 0..11.
void emit_variant(Guest& g, Rng& r, Cls c, bool red_zone, std::vector<Variant>& out) {
  Variant v{c};
  const unsigned nreg = red_zone ? 12 : 16;
  v.dst = r.below(nreg);
  const unsigned src = r.below(nreg), merge = r.below(nreg);
  v.fn = g.fn();
  if (red_zone)
    for (unsigned k = 0; k < 4; ++k)
      g.ins(ZYDIS_MNEMONIC_VMOVDQU, {M(ZYDIS_REGISTER_RSP, -32 * static_cast<int64_t>(k + 1), 32), R(Y(12 + k))});
  if (c == Cls::RcpPsMemRsp) g.ins(ZYDIS_MNEMONIC_MOVUPS, {M(ZYDIS_REGISTER_RSP, 8, 16), R(X(src))});
  v.site = g.pc();
  switch (c) {
    case Cls::RcpPs: g.ins(ZYDIS_MNEMONIC_RCPPS, {R(X(v.dst)), R(X(src))}); break;
    case Cls::RcpPsMemRsp: g.ins(ZYDIS_MNEMONIC_RCPPS, {R(X(v.dst)), M(ZYDIS_REGISTER_RSP, 8, 16)}); break;
    case Cls::RsqrtSs: g.ins(ZYDIS_MNEMONIC_RSQRTSS, {R(X(v.dst)), M(ZYDIS_REGISTER_RBX, 4 * r.below(64), 4)}); break;
    case Cls::VRcpPsY: g.ins(ZYDIS_MNEMONIC_VRCPPS, {R(Y(v.dst)), R(Y(src))}); break;
    case Cls::VRsqrtSs: g.ins(ZYDIS_MNEMONIC_VRSQRTSS, {R(X(v.dst)), R(X(merge)), R(X(src))}); break;
    case Cls::Extrq: {
      std::vector<uint8_t> b{0x66};  // EXTRQ xmm, len, idx = 66 [REX.B] 0F 78 /0 ib ib (AMD APM Vol. 4)
      if (v.dst >= 8) b.push_back(0x41);
      b.insert(b.end(), {0x0F, 0x78, static_cast<uint8_t>(0xC0 | (v.dst & 7)), static_cast<uint8_t>(r.below(64)),
                         static_cast<uint8_t>(r.below(64))});
      g.bytes(b);
      break;
    }
    case Cls::Insertq: {
      std::vector<uint8_t> b{0xF2};  // INSERTQ xmm, xmm, len, idx = F2 [REX] 0F 78 /r ib ib
      const uint8_t rex = static_cast<uint8_t>(0x40 | (v.dst >= 8 ? 4 : 0) | (src >= 8 ? 1 : 0));
      if (rex != 0x40) b.push_back(rex);
      b.insert(b.end(), {0x0F, 0x78, static_cast<uint8_t>(0xC0 | ((v.dst & 7) << 3) | (src & 7)),
                         static_cast<uint8_t>(r.below(64)), static_cast<uint8_t>(r.below(64))});
      g.bytes(b);
      break;
    }
    case Cls::Clzero: g.bytes({0x0F, 0x01, 0xFC}); break;
    case Cls::Cpuid: g.bytes({0x0F, 0xA2}); break;
    case Cls::Rdtsc: g.bytes({0x0F, 0x31}); break;
    case Cls::Rdtscp: g.bytes({0x0F, 0x01, 0xF9}); break;
    case Cls::MonitorX: g.bytes({0x0F, 0x01, 0xFA}); break;
    case Cls::MwaitX: g.bytes({0x0F, 0x01, 0xFB}); break;
    case Cls::MovntSd: g.ins(ZYDIS_MNEMONIC_MOVNTSD, {M(ZYDIS_REGISTER_RBX, 8 * r.below(64), 8), R(X(src))}); break;
  }
  g.nop5();
  if (red_zone)
    for (unsigned k = 0; k < 4; ++k)
      g.ins(ZYDIS_MNEMONIC_VMOVDQU, {R(Y(12 + k)), M(ZYDIS_REGISTER_RSP, -32 * static_cast<int64_t>(k + 1), 32)});
  g.ret();
  out.push_back(v);
}

struct Img {
  std::unique_ptr<Patched> p;
  std::vector<Variant> v;
};

Img build(bool red_zone, uint64_t seed) {
  Img im;
  im.p = make_patched();
  Guest g(im.p->base);
  Rng r(seed);
  for (int c = 0; c < kClasses; ++c)
    for (int k = 0; k < 4; ++k) emit_variant(g, r, static_cast<Cls>(c), red_zone, im.v);
  PatchPolicy pol;
  pol.guest_has_red_zone = red_zone;
  finish(*im.p, g, pol);
  return im;
}

// Bytes of the output the original instruction may write: GPR mask + per-YMM byte ranges.
struct Writes {
  uint16_t gprs = 0;
  int vreg = -1;
  unsigned vbytes = 0;  // bytes [0, vbytes) of YMM vreg
};
Writes writes_of(const Variant& v) {
  Writes w;
  switch (v.cls) {
    case Cls::RcpPs:
    case Cls::RcpPsMemRsp: w.vreg = static_cast<int>(v.dst); w.vbytes = 16; break;  // legacy: upper half kept
    case Cls::RsqrtSs: w.vreg = static_cast<int>(v.dst); w.vbytes = 4; break;        // legacy scalar: low lane only
    case Cls::VRcpPsY:
    case Cls::VRsqrtSs: w.vreg = static_cast<int>(v.dst); w.vbytes = 32; break;      // VEX: whole register
    case Cls::Extrq:
    case Cls::Insertq: w.vreg = static_cast<int>(v.dst); w.vbytes = 8; break;        // model keeps the high quadword
    case Cls::Cpuid: w.gprs = (1u << kRax) | (1u << kRbx) | (1u << kRcx) | (1u << kRdx); break;
    case Cls::Rdtsc: w.gprs = (1u << kRax) | (1u << kRdx); break;
    case Cls::Rdtscp: w.gprs = (1u << kRax) | (1u << kRcx) | (1u << kRdx); break;
    default: break;  // CLZERO / MOVNTSD write memory only; MONITORX / MWAITX nothing
  }
  return w;
}

int run_invariants(Img& im, Cls c, uint64_t seed, int states) {
  Rng r(seed);
  int bad = 0;
  std::vector<const Variant*> vs;
  for (const auto& v : im.v)
    if (v.cls == c) vs.push_back(&v);
  for (const Variant* v : vs) {
    const PatchSite* s = im.p->site_at(v->site);
    VI_REQUIRE(s && s->method != PatchMethod::Refused);
  }
  for (int it = 0; it < states; ++it) {
    const Variant& v = *vs[static_cast<size_t>(it) % vs.size()];
    CpuState in = random_state(r, c <= Cls::VRsqrtSs);
    in.gpr[kRbx] = reinterpret_cast<uint64_t>(g_mem);
    if (c == Cls::Clzero) in.gpr[kRax] = reinterpret_cast<uint64_t>(g_mem) + r.below(sizeof g_mem);
    CpuState out{};
    run_with_state(in, out, im.p->code_at(v.fn));
    // Start from the output and put back the input value of everything the instruction may write: what remains
    // must equal the input.
    CpuState masked = out;
    const Writes w = writes_of(v);
    for (int i = 0; i < 16; ++i)
      if ((w.gprs >> i) & 1) masked.gpr[i] = in.gpr[i];
    if (w.vreg >= 0) std::memcpy(masked.ymm[w.vreg], in.ymm[w.vreg], w.vbytes);
    const std::string d = diff_state(masked, expected_base(in));
    if (!d.empty() && ++bad <= 5)
      std::fprintf(stderr, "    %s fn=%llx: %s\n", kName[static_cast<int>(c)], (unsigned long long)v.fn, d.c_str());
  }
  return bad;
}

bool writes_flags(const DecodedInsn& d) {
  const ZydisAccessedFlags* f = d.zi.cpu_flags;
  return f && (f->modified | f->set_0 | f->set_1 | f->undefined) != 0;
}

// Static check of one trampoline (see file comment). Returns an empty string or the first violation.
std::string check_trampoline(const TrampolineInfo& t, bool red_zone) {
  Decoder dec;
  const auto* code = reinterpret_cast<const uint8_t*>(t.begin);
  const size_t n = static_cast<size_t>(t.end - t.begin);
  int64_t rsp = 0;  // RSP relative to the guest RSP at the site
  bool flags_saved = false;
  std::vector<uint32_t> boundaries;
  char b[200];
  for (size_t off = 0; off < n;) {
    DecodedInsn d;
    if (!dec.decode_full(std::span<const uint8_t>(code + off, n - off), t.begin + off, d)) return "undecodable byte";
    boundaries.push_back(static_cast<uint32_t>(off));
    const auto mn = d.zi.mnemonic;
    const bool lea_rsp = mn == ZYDIS_MNEMONIC_LEA && d.ops[0].reg.value == ZYDIS_REGISTER_RSP;
    if (off == t.alloc_begin && t.stack_bytes && !lea_rsp) return "alloc_begin is not lea rsp";
    if (t.stack_bytes && off == t.alloc_end && t.saves_flags && mn != ZYDIS_MNEMONIC_PUSHFQ) return "no pushfq at alloc_end";
    if (t.stack_bytes && off == t.epilog_begin && mn != (t.saves_flags ? ZYDIS_MNEMONIC_POPFQ : ZYDIS_MNEMONIC_LEA))
      return "unexpected first epilog instruction";
    // Explicit memory writes relative to RSP: never below RSP, never into the red zone, inside the K area.
    for (uint8_t i = 0; i < d.zi.operand_count_visible; ++i) {
      const auto& op = d.ops[i];
      if (op.type != ZYDIS_OPERAND_TYPE_MEMORY || !(op.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE)) continue;
      if (op.mem.base != ZYDIS_REGISTER_RSP) continue;
      const int64_t at = rsp + op.mem.disp.value;
      if (op.mem.disp.value < 0) return "memory write below RSP";
      if (at < -static_cast<int64_t>(t.stack_bytes) || at + op.size / 8 > (red_zone ? -128 : 0)) {
        std::snprintf(b, sizeof b, "write at guest RSP%+lld outside the K area", (long long)at);
        return b;
      }
    }
    if (mn == ZYDIS_MNEMONIC_PUSHFQ) {
      rsp -= 8;
      flags_saved = true;
    } else if (mn == ZYDIS_MNEMONIC_POPFQ) {
      rsp += 8;
      flags_saved = false;
    } else if (lea_rsp) {
      if (d.ops[1].mem.base != ZYDIS_REGISTER_RSP || d.ops[1].mem.index != ZYDIS_REGISTER_NONE) return "odd lea rsp";
      rsp += d.ops[1].mem.disp.value;
    } else {
      for (uint8_t i = 0; i < d.zi.operand_count; ++i)
        if (d.ops[i].type == ZYDIS_OPERAND_TYPE_REGISTER && d.ops[i].reg.value == ZYDIS_REGISTER_RSP &&
            (d.ops[i].actions & ZYDIS_OPERAND_ACTION_MASK_WRITE))
          return "unexpected RSP write";
      // Flag writers only between PUSHFQ and POPFQ (the guest neighbours moved here are NOPs in this image).
      if (writes_flags(d) && !flags_saved) {
        std::snprintf(b, sizeof b, "%s writes RFLAGS outside a PUSHFQ/POPFQ pair", ZydisMnemonicGetString(mn));
        return b;
      }
    }
    if (t.stack_bytes && off >= t.prolog_size && off < t.epilog_begin && rsp != -static_cast<int64_t>(t.stack_bytes))
      return "RSP not constant between prolog and epilog";
    off += d.insn.length;
    if (off == n && !(mn == ZYDIS_MNEMONIC_JMP && d.insn.has_target && d.insn.target == t.span_end))
      return "trampoline does not end with jmp span_end";
  }
  if (rsp != 0) return "RSP not restored at the end";
  auto boundary = [&](uint32_t o) { return std::find(boundaries.begin(), boundaries.end(), o) != boundaries.end(); };
  if (t.stack_bytes && !(boundary(t.alloc_begin) && boundary(t.alloc_end) && boundary(t.prolog_size) &&
                         boundary(t.epilog_begin) && boundary(t.epilog_end)))
    return "TrampolineInfo offsets are not instruction boundaries";
  if (t.stack_bytes && (t.stack_bytes % 16 != 0 || (red_zone && t.stack_bytes < 128 + 16)))
    return "K is not a multiple of 16 (or lacks the 128-byte red zone)";
  return {};
}

void invariants_for(bool red_zone, uint64_t seed) {
  Img im = build(red_zone, seed);
  int total_bad = 0;
  for (int c = 0; c < kClasses; ++c) {
    const int bad = run_invariants(im, static_cast<Cls>(c), seed + static_cast<uint64_t>(c), 500);
    std::printf("    %-11s %s 500 random states: %d violations\n", kName[c], red_zone ? "red-zone" : "win64   ", bad);
    total_bad += bad;
  }
  VI_CHECK_EQ(total_bad, 0);
  int checked = 0;
  for (const auto& t : im.p->em.trampolines) {
    const std::string why = check_trampoline(t, red_zone);
    if (!why.empty()) std::fprintf(stderr, "    trampoline for %llx: %s\n", (unsigned long long)t.site, why.c_str());
    VI_CHECK(why.empty());
    ++checked;
  }
  std::printf("    %d trampolines statically checked (%s)\n", checked, red_zone ? "red-zone" : "win64");
  VI_CHECK(checked >= 40);
}

}  // namespace

VI_TEST(patch_invariants_win64) { invariants_for(false, 0x1A1A); }

VI_TEST(patch_invariants_red_zone_guest) { invariants_for(true, 0x2B2B); }

// Sensitivity check of the red-zone probe: with the Win64 policy (no red zone reserved) the same probe code MUST
// see stack-using replacements overwrite [rsp-128, rsp); otherwise the red-zone test above could pass vacuously.
VI_TEST(patch_invariants_red_zone_probe_is_sensitive) {
  Img im;
  im.p = make_patched();
  Guest g(im.p->base);
  Rng r(77);
  emit_variant(g, r, Cls::Cpuid, /*red_zone=*/true, im.v);  // probe code around the site...
  finish(*im.p, g, PatchPolicy{});                           // ...but planned for a Win64 guest
  CpuState in = random_state(r, false), out{};
  run_with_state(in, out, im.p->code_at(im.v[0].fn));
  bool clobbered = false;
  for (unsigned k = 12; k < 16; ++k) clobbered |= std::memcmp(out.ymm[k], in.ymm[k], 32) != 0;
  VI_CHECK(clobbered);
}

VI_TEST(patch_invariants_trampoline_info) {
  Img im = build(false, 0x3C3C);
  size_t with_stack = 0, with_flags = 0, stackless = 0;
  for (const auto& t : im.p->em.trampolines) {
    VI_CHECK(t.begin < t.end && t.end <= im.p->region + im.p->em.data_offset);
    VI_CHECK(t.span_end - t.span_begin >= 5);
    VI_CHECK(t.guest_function != 0);
    if (t.stack_bytes) {
      ++with_stack;
      VI_CHECK(t.alloc_begin < t.alloc_end && t.alloc_end <= t.prolog_size && t.prolog_size < t.epilog_begin &&
               t.epilog_begin < t.epilog_end && t.epilog_end < t.end - t.begin);
      with_flags += t.saves_flags;
    } else {
      ++stackless;
      VI_CHECK(t.prolog_size == 0 && t.epilog_end == 0);
    }
  }
  std::printf("    %zu trampolines with a stack frame (%zu save flags), %zu stack-free (RDTSC/RDTSCP)\n", with_stack,
              with_flags, stackless);
  VI_CHECK(with_stack > 0 && with_flags > 0 && stackless > 0);
}
