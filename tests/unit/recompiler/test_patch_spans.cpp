// Span rules of the patcher (vi/recomp/patcher.h): a jcc/jump-table/block-start target is never placed strictly
// inside a span; calls, returns, indirect branches and RSP writers are never moved; adjacent patch sites never
// share bytes; a RIP-relative load moved into a trampoline reads the same absolute address and a moved Jcc still
// reaches its target; register-form EXTRQ/INSERTQ go to the VEH (and are refused for red-zone guests); an
// out-of-reach region is an error. Synthetic cases are executed with the CPU-state harness; the real guest_dll and
// the system ntdll.dll are planned + emitted and every relocated instruction is decoded back and compared.
#include <set>

#include "patch_test_util.h"
#include "seh_helper.h"
#include "vi/recomp/decoder.h"
#include "vi/recomp/sse4a.h"
#include "x64_emit.h"  // white-box: detail::relocatable / detail::emit_relocated (INCLUDES src/recompiler)

using namespace pt;

namespace {

// Every address control can enter at (independent re-implementation of the planner's set).
std::set<uint64_t> entry_set(const Image& img, const Program& prog) {
  std::set<uint64_t> e;
  for (const auto& f : prog.functions) {
    e.insert(f.entry);
    for (const auto& b : f.blocks) e.insert(b.start);
    for (const auto& jt : f.jump_tables) e.insert(jt.targets.begin(), jt.targets.end());
    for (const auto& c : f.calls)
      if (c.direct) e.insert(c.target);
    for (const auto& t : f.tail_calls) e.insert(t.second);
  }
  for (const auto& h : img.function_hints) e.insert(h.addr);
  for (const auto& x : img.exports) e.insert(x.addr);
  return e;
}

// Structural checks valid for any plan + emission. Returns the number of trampolines checked.
size_t check_structure(const Image& img, const Program& prog, const PatchPlan& plan, const EmittedPatches& em,
                       const uint8_t* region_bytes) {
  const std::set<uint64_t> entries = entry_set(img, prog);
  std::vector<std::pair<uint64_t, uint64_t>> spans;
  for (const auto& s : plan.sites) {
    if (s.method == PatchMethod::Refused) continue;
    VI_CHECK(s.span_end > s.span_begin);
    if (s.method == PatchMethod::Trampoline) {
      VI_CHECK(s.span_end - s.span_begin >= 5);
      for (auto it = entries.upper_bound(s.span_begin); it != entries.end() && *it < s.span_end; ++it) {
        std::fprintf(stderr, "    span [%llx,%llx) contains the branch target %llx\n", (unsigned long long)s.span_begin,
                     (unsigned long long)s.span_end, (unsigned long long)*it);
        VI_CHECK(false);
      }
    }
    spans.emplace_back(s.span_begin, s.span_end);
  }
  std::sort(spans.begin(), spans.end());
  for (size_t i = 1; i < spans.size(); ++i) VI_CHECK(spans[i - 1].second <= spans[i].first);  // disjoint

  // No load-time relocation may patch a byte of a rewritten span (a fix-up writes at most 8 bytes from its address,
  // so any relocation starting in [span_begin - 7, span_end) is a violation).
  std::vector<uint64_t> relocs;
  for (const auto& r : img.relocations)
    if (r.type != 0) relocs.push_back(r.addr);
  std::sort(relocs.begin(), relocs.end());
  for (const auto& s : plan.sites) {
    if (s.method != PatchMethod::Trampoline && s.method != PatchMethod::InlineRewrite) continue;
    const auto it = std::lower_bound(relocs.begin(), relocs.end(), s.span_begin >= 7 ? s.span_begin - 7 : 0);
    if (it != relocs.end() && *it < s.span_end) {
      std::fprintf(stderr, "    span [%llx,%llx) holds the relocation at %llx\n", (unsigned long long)s.span_begin,
                   (unsigned long long)s.span_end, (unsigned long long)*it);
      VI_CHECK(false);
    }
  }

  // Image writes: jmp rel32 to the trampoline + NOP fill; relocated instructions equal the originals.
  Decoder dec;
  size_t checked = 0;
  for (const auto& t : em.trampolines) {
    const auto w = std::find_if(em.image_writes.begin(), em.image_writes.end(),
                                [&](const ImageWrite& x) { return x.address == t.span_begin; });
    VI_REQUIRE(w != em.image_writes.end());
    VI_REQUIRE(w->bytes.size() == t.span_end - t.span_begin && w->bytes[0] == 0xE9);
    int32_t rel = 0;
    std::memcpy(&rel, w->bytes.data() + 1, 4);
    VI_CHECK_EQ(t.span_begin + 5 + static_cast<uint64_t>(static_cast<int64_t>(rel)), t.begin);
    for (size_t off = 5; off < w->bytes.size();) {
      DecodedInsn d;
      VI_REQUIRE(dec.decode_full(std::span<const uint8_t>(w->bytes).subspan(off), t.span_begin + off, d));
      VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_NOP);
      off += d.insn.length;
    }
    const PatchSite* site = nullptr;
    for (const auto& s : plan.sites)
      if (s.address == t.site) site = &s;
    VI_REQUIRE(site != nullptr);
    const uint8_t* code = region_bytes + (t.begin - em.region_base);
    const size_t len = static_cast<size_t>(t.end - t.begin);
    // Walk the relocated prefix [0, replacement_begin) and suffix [replacement_end, len - 5).
    size_t off = 0;
    for (uint64_t a : site->moved) {
      if (a == site->address) {
        VI_CHECK_EQ(off, static_cast<size_t>(t.replacement_begin));
        off = t.replacement_end;
        continue;
      }
      DecodedInsn o, r;
      VI_REQUIRE(dec.decode_at(img, a, o));
      VI_REQUIRE(off < len && dec.decode_full(std::span<const uint8_t>(code + off, len - off), t.begin + off, r));
      VI_CHECK(r.zi.mnemonic == o.zi.mnemonic);
      VI_CHECK(r.insn.has_target == o.insn.has_target && r.insn.target == o.insn.target);
      VI_CHECK(r.insn.has_mem_slot == o.insn.has_mem_slot && r.insn.mem_slot == o.insn.mem_slot);
      off += r.insn.length;
    }
    VI_CHECK_EQ(off + 5, len);  // then exactly the final jmp
    DecodedInsn j;
    VI_REQUIRE(dec.decode_full(std::span<const uint8_t>(code + off, len - off), t.begin + off, j));
    VI_CHECK(j.zi.mnemonic == ZYDIS_MNEMONIC_JMP && j.insn.target == t.span_end);
    ++checked;
  }
  return checked;
}

struct Fx {
  std::unique_ptr<Patched> p;
  uint64_t fnA = 0, fnB = 0, fnC = 0, fnRet = 0, fnD = 0, fnE = 0, fnF = 0, fnG = 0, fnH = 0, fnI = 0, fnJ = 0,
           fnK = 0, fnL = 0;
  uint64_t qword = 0;
};
constexpr uint64_t kQ = 0x1122334455667788ull;

Fx& fx() {
  static std::unique_ptr<Fx> f;
  if (f) return *f;
  f = std::make_unique<Fx>();
  f->p = make_patched();
  Guest g(f->p->base);
  f->qword = g.data(&kQ, 8, 8);
  // A: forward blocked by a loop target, backward over `mov r8d, 3`.
  f->fnA = g.fn();
  g.bytes({0x41, 0xB8, 0x03, 0x00, 0x00, 0x00});  // +0  mov r8d, 3
  g.bytes({0x0F, 0xA2});                          // +6  cpuid          <- site
  g.bytes({0x49, 0xFF, 0xC1});                    // +8  L: inc r9      <- jnz target
  g.bytes({0x41, 0xFF, 0xC8});                    // +B  dec r8d
  g.bytes({0x75, 0xF8});                          // +E  jnz L
  g.ret();                                        // +10
  // B: the site is a jz target and the next instruction a jb target: no span.
  f->fnB = g.fn();
  g.bytes({0x85, 0xC9});        // +0 test ecx, ecx
  g.bytes({0x74, 0x01});        // +2 jz +5
  g.bytes({0x90});              // +4 nop
  g.bytes({0x0F, 0xA2});        // +5 cpuid         <- site, block start
  g.bytes({0xFF, 0xC0});        // +7 L2: inc eax   <- jb target
  g.bytes({0x83, 0xF8, 0x0A});  // +9 cmp eax, 10
  g.bytes({0x72, 0xF9});        // +C jb L2
  g.ret();
  // C: two adjacent sites.
  f->fnC = g.fn();
  g.bytes({0x0F, 0xA2});
  g.bytes({0x0F, 0xA2});
  g.nop5();
  g.ret();
  // D: call before, ret after.
  f->fnRet = g.fn();
  g.ret();
  f->fnD = g.fn();
  g.ins(ZYDIS_MNEMONIC_CALL, {I(f->fnRet)});
  g.bytes({0x0F, 0xA2});
  g.ret();
  // E: push/pop around the site (RSP writers).
  f->fnE = g.fn();
  g.bytes({0x53, 0x0F, 0xA2, 0x5B});  // push rbx; cpuid; pop rbx
  g.ret();
  // F: indirect jump after the site.
  f->fnF = g.fn();
  g.bytes({0x0F, 0xA2, 0xFF, 0xE0});  // cpuid; jmp rax
  // G: RIP-relative load moved backward into the trampoline.
  f->fnG = g.fn();
  g.ins(ZYDIS_MNEMONIC_MOV, {R(ZYDIS_REGISTER_R9), RIP(f->qword, 8)});
  g.bytes({0x0F, 0xA2});
  g.ret();
  // H: RIP-relative LEA moved backward (RDTSC site).
  f->fnH = g.fn();
  g.ins(ZYDIS_MNEMONIC_LEA, {R(ZYDIS_REGISTER_R10), RIP(f->qword, 8)});
  g.bytes({0x0F, 0x31});
  g.ret();
  // I: Jcc moved forward into the trampoline (rel8 -> rel32).
  f->fnI = g.fn();
  g.bytes({0x0F, 0x01, 0xF9});                    // +0 rdtscp      <- site
  g.bytes({0x74, 0x07});                          // +3 jz +C
  g.bytes({0x41, 0xBB, 0x01, 0x00, 0x00, 0x00});  // +5 mov r11d, 1
  g.ret();                                        // +B
  g.bytes({0x41, 0xBB, 0x02, 0x00, 0x00, 0x00});  // +C mov r11d, 2
  g.ret();
  // Load-time relocations (DIR64 base relocation on an imm64 / HIGHLOW-style absolute disp32). Not executed.
  // J: the only forward neighbour of the site holds a relocation -> never moved (backward: the function entry).
  //    mov r10, imm64 = REX.W+B B8+2 io (Intel SDM Vol. 2B, MOV: REX.W + B8+ rd io).
  auto imm64_with_reloc = [&](uint8_t rex, uint8_t opc) {
    g.bytes({rex, opc});
    g.reloc(g.pc());
    for (int i = 0; i < 8; ++i) g.code.push_back(static_cast<uint8_t>(kQ >> (8 * i)));
  };
  f->fnJ = g.fn();
  g.bytes({0x0F, 0xA2});         // +0 cpuid            <- site
  imm64_with_reloc(0x49, 0xBA);  // +2 mov r10, imm64   (relocation at +4)
  g.ret();
  // L: the same, backward: the relocated imm64 precedes the site and the ret follows it.
  f->fnL = g.fn();
  imm64_with_reloc(0x49, 0xBA);  // +0 mov r10, imm64   (relocation at +2)
  g.bytes({0x0F, 0xA2});         // +A cpuid            <- site
  g.ret();
  // K: the site itself holds a relocation: movntsd [disp32], xmm0 = F2 0F 2B /r with ModRM 04 + SIB 25 (no base,
  //    no index: absolute disp32, Intel SDM Vol. 2A Table 2-3) -> an InlineRewrite candidate that must be refused.
  f->fnK = g.fn();
  g.bytes({0xF2, 0x0F, 0x2B, 0x04, 0x25});
  g.reloc(g.pc(), IMAGE_REL_BASED_HIGHLOW);
  g.bytes({0x00, 0x10, 0x00, 0x00});
  g.ret();
  finish(*f->p, g, PatchPolicy{});
  return *f;
}

const PatchSite& site(uint64_t va) {
  const PatchSite* s = fx().p->site_at(va);
  VI_REQUIRE(s != nullptr);
  return *s;
}

CpuidLeaf lookup(const PatchPlan& plan, uint32_t leaf, uint32_t sub) {
  for (const auto& c : plan.cpuid_profile)
    if (c.leaf == leaf && (!c.match_subleaf || c.subleaf == sub)) return c;
  return {};
}

}  // namespace

VI_TEST(spans_never_contain_a_branch_target) {
  Fx& f = fx();
  const PatchSite& a = site(f.fnA + 6);
  VI_CHECK(a.method == PatchMethod::Trampoline);
  VI_CHECK_EQ(a.span_begin, f.fnA);      // grew backward over mov r8d, 3 ...
  VI_CHECK_EQ(a.span_end, f.fnA + 8);    // ... and stopped before the loop target
  const PatchSite& b = site(f.fnB + 5);
  std::printf("    B: %s (%s)\n", std::string(to_string(b.method)).c_str(), b.reason.c_str());
  VI_CHECK(b.method == PatchMethod::Refused);
  VI_CHECK(b.reason.find("branch target") != std::string::npos);
  const size_t n = check_structure(f.p->img, f.p->prog, f.p->plan, f.p->em, f.p->em.region.data());
  std::printf("    %zu trampolines structurally checked\n", n);
  VI_CHECK(n >= 5);
  // Execute A: the loop body after the span runs 3 times, CPUID answers from the table.
  Rng r(5);
  for (int it = 0; it < 100; ++it) {
    CpuState in = random_state(r, false), out{};
    if (r.chance(70)) in.gpr[kRax] = r.chance(50) ? 0 : 0x80000001u;
    run_with_state(in, out, f.p->code_at(f.fnA));
    CpuState want = expected_base(in);
    const CpuidLeaf c = lookup(f.p->plan, static_cast<uint32_t>(in.gpr[kRax]), static_cast<uint32_t>(in.gpr[kRcx]));
    want.gpr[kRax] = c.eax;
    want.gpr[kRbx] = c.ebx;
    want.gpr[kRcx] = c.ecx;
    want.gpr[kRdx] = c.edx;
    want.gpr[kR8] = 0;
    want.gpr[kR9] = in.gpr[kR9] + 3;
    // inc/dec write arithmetic flags: take them from the output (their correctness is not the span rule's concern).
    want.rflags = out.rflags;
    const std::string d = diff_state(out, want);
    if (!d.empty()) std::fprintf(stderr, "    A it=%d: %s\n", it, d.c_str());
    VI_CHECK(d.empty());
  }
}

VI_TEST(spans_never_move_calls_returns_indirect_branches_or_rsp_writers) {
  Fx& f = fx();
  const PatchSite& d = site(f.fnD + 5);
  const PatchSite& e = site(f.fnE + 1);
  const PatchSite& fi = site(f.fnF);
  for (const PatchSite* s : {&d, &e, &fi}) {
    std::printf("    %llx: %s (%s)\n", (unsigned long long)s->address, std::string(to_string(s->method)).c_str(),
                s->reason.c_str());
    VI_CHECK(s->method == PatchMethod::Refused);
  }
  VI_CHECK(d.reason.find("call") != std::string::npos && d.reason.find("ret") != std::string::npos);
  VI_CHECK(e.reason.find("writes RSP") != std::string::npos);
  VI_CHECK(fi.reason.find("indirect branch") != std::string::npos);
}

VI_TEST(spans_adjacent_sites_never_share_bytes) {
  Fx& f = fx();
  const PatchSite& first = site(f.fnC);
  const PatchSite& second = site(f.fnC + 2);
  VI_CHECK(first.method == PatchMethod::Refused);
  VI_CHECK(first.reason.find("itself a patch site") != std::string::npos);
  VI_CHECK(second.method == PatchMethod::Trampoline);
  VI_CHECK_EQ(second.span_begin, f.fnC + 2);
  // Run with EAX = 0: the first (native) CPUID returns leaf 0 (identical on every core), whose EAX/ECX select the
  // second, patched CPUID's table entry.
  Rng rng(11);
  CpuState in = random_state(rng, false), out{};
  in.gpr[kRax] = 0;
  run_with_state(in, out, f.p->code_at(f.fnC));
  int r0[4] = {};
  __cpuidex(r0, 0, static_cast<int>(in.gpr[kRcx]));
  const CpuidLeaf c = lookup(f.p->plan, static_cast<uint32_t>(r0[0]), static_cast<uint32_t>(r0[2]));
  VI_CHECK_EQ(out.gpr[kRax], uint64_t{c.eax});
  VI_CHECK_EQ(out.gpr[kRbx], uint64_t{c.ebx});
  VI_CHECK_EQ(out.gpr[kRcx], uint64_t{c.ecx});
  VI_CHECK_EQ(out.gpr[kRdx], uint64_t{c.edx});
}

VI_TEST(spans_rip_relative_operands_keep_their_absolute_address) {
  Fx& f = fx();
  const PatchSite& g = site(f.fnG + 7);
  VI_CHECK(g.method == PatchMethod::Trampoline && g.span_begin == f.fnG && g.moved.size() == 2);
  const PatchSite& h = site(f.fnH + 7);
  VI_CHECK(h.method == PatchMethod::Trampoline && h.span_begin == f.fnH);
  Rng r(21);
  for (int it = 0; it < 50; ++it) {
    CpuState in = random_state(r, false), out{};
    run_with_state(in, out, f.p->code_at(f.fnG));
    VI_CHECK_EQ(out.gpr[kR9], kQ);  // the relocated `mov r9, [rip+X]` read the original qword
    run_with_state(in, out, f.p->code_at(f.fnH));
    VI_CHECK_EQ(out.gpr[kR10], f.qword);  // the relocated `lea r10, [rip+X]` computed the original address
  }
  // Decoded from the trampoline: the first instruction is the relocated load with the same absolute address.
  Decoder dec;
  for (const auto& t : f.p->em.trampolines)
    if (t.site == g.address) {
      DecodedInsn d;
      VI_REQUIRE(dec.decode_full(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(t.begin), 15), t.begin, d));
      VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_MOV && d.insn.has_mem_slot && d.insn.mem_slot == f.qword);
      std::printf("    relocated: %s -> absolute 0x%llx\n", dec.format(d).c_str(), (unsigned long long)d.insn.mem_slot);
    }
}

VI_TEST(spans_moved_jcc_reaches_its_target) {
  Fx& f = fx();
  const PatchSite& s = site(f.fnI);
  VI_CHECK(s.method == PatchMethod::Trampoline && s.span_end == f.fnI + 5 && s.moved.size() == 2);
  for (const auto& t : f.p->em.trampolines)
    if (t.site == s.address) {
      Decoder dec;
      DecodedInsn d;
      const auto* code = reinterpret_cast<const uint8_t*>(t.begin);
      VI_REQUIRE(dec.decode_full(std::span<const uint8_t>(code + t.replacement_end, 15), t.begin + t.replacement_end, d));
      VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_JZ && d.insn.target == f.fnI + 0xC && d.insn.length == 6);  // rel32
    }
  Rng r(31);
  for (int it = 0; it < 64; ++it) {
    CpuState in = random_state(r, false), out{};
    const bool zf = it & 1;
    in.rflags = (in.rflags & ~uint64_t{0x40}) | (zf ? 0x40 : 0);
    run_with_state(in, out, f.p->code_at(f.fnI));
    VI_CHECK_EQ(out.gpr[kR11], uint64_t{zf ? 2u : 1u});
    const uint64_t g = guest_tsc_model(f.p->data->tsc_last_raw, 0, 0, kTscMultIdentity);
    VI_CHECK_EQ(out.gpr[kRax], g & 0xFFFFFFFFull);
    VI_CHECK_EQ(out.gpr[kRdx], g >> 32);
  }
}

VI_TEST(spans_never_rewrite_or_move_load_time_relocations) {
  Fx& f = fx();
  const PatchSite& j = site(f.fnJ);
  const PatchSite& l = site(f.fnL + 10);
  const PatchSite& k = site(f.fnK);
  for (const PatchSite* s : {&j, &l, &k}) {
    std::printf("    %llx %s: %s (%s)\n", (unsigned long long)s->address, s->mnemonic.c_str(),
                std::string(to_string(s->method)).c_str(), s->reason.c_str());
    VI_CHECK(s->method == PatchMethod::Refused);
    VI_CHECK(s->reason.find("load-time relocation") != std::string::npos);
  }
  VI_CHECK(k.kind == PatchKind::Movnt);  // it would otherwise be an InlineRewrite
  // Nothing in the emission touches the relocated bytes.
  for (const auto& w : f.p->em.image_writes)
    for (uint64_t fn : {f.fnJ, f.fnL, f.fnK}) VI_CHECK(w.address + w.bytes.size() <= fn || w.address >= fn + 16);
}

VI_TEST(spans_register_form_sse4a_uses_veh_and_is_refused_for_red_zone) {
  auto build = [](const PatchPolicy& pol) {
    auto p = make_patched();
    Guest g(p->base);
    g.fn();
    g.bytes({0x66, 0x0F, 0x79, 0xC1});  // extrq xmm0, xmm1    (AMD APM Vol. 4: 66 0F 79 /r)
    g.nop5();
    g.ret();
    g.fn();
    g.bytes({0xF2, 0x0F, 0x79, 0xC1});  // insertq xmm0, xmm1  (F2 0F 79 /r)
    g.nop5();
    g.ret();
    finish(*p, g, pol);
    return p;
  };
  PatchPolicy red;
  red.guest_has_red_zone = true;
  auto pr = build(red);
  for (const auto& s : pr->plan.sites) {
    std::printf("    red zone: %s -> %s (%s)\n", s.mnemonic.c_str(), std::string(to_string(s.method)).c_str(),
                s.reason.c_str());
    VI_CHECK(s.method == PatchMethod::Refused);
    VI_CHECK(s.reason.find("red zone") != std::string::npos);
  }
  PatchPolicy noveh;
  noveh.allow_veh_traps = false;
  auto pn = build(noveh);
  for (const auto& s : pn->plan.sites) VI_CHECK(s.method == PatchMethod::Refused && s.reason.find("disabled") != std::string::npos);

  auto pd = build(PatchPolicy{});
  VI_REQUIRE(pd->em.veh_sites.size() == 2);
  VI_CHECK(pd->plan.sse4a_emulated);
  if (sse4a::host_has_sse4a()) VI_SKIP("host supports SSE4a natively: the VEH path is not exercised");
  VI_REQUIRE(sse4a::VehBridge::install());
  for (const auto& v : pd->em.veh_sites) sse4a::VehBridge::register_site(reinterpret_cast<const void*>(v.address), v.length);
  Rng r(41);
  int bad = 0;
  for (int it = 0; it < 200; ++it) {
    const bool ins = it & 1;
    CpuState in = random_state(r, false), out{};
    const unsigned long code = run_with_state_seh(&in, &out, pd->code_at(pd->img.function_hints[ins ? 1 : 0].addr));
    CpuState want = expected_base(in);
    sse4a::U128 d{}, s{};
    std::memcpy(&d, in.ymm[0], 16);
    std::memcpy(&s, in.ymm[1], 16);
    const sse4a::U128 res = ins ? sse4a::insertq_reg(d, s) : sse4a::extrq_reg(d, s);
    std::memcpy(want.ymm[0], &res, 16);
    const std::string diff = diff_state(out, want);
    if ((code != 0 || !diff.empty()) && ++bad <= 3)
      std::fprintf(stderr, "    veh %s: exception 0x%08lx %s\n", ins ? "insertq" : "extrq", code, diff.c_str());
  }
  for (const auto& v : pd->em.veh_sites) sse4a::VehBridge::unregister_site(reinterpret_cast<const void*>(v.address));
  sse4a::VehBridge::uninstall();
  VI_CHECK_EQ(bad, 0);
}

// Host rule: a replacement whose own code the scan's host cannot execute is never planned as a trampoline. Without
// BMI2, RDTSC/RDTSCP (RORX/MULX) are refused and the EXTRQ immediate form (PEXT/PDEP) falls back to the VEH; without
// AVX the VEX RCP form is refused; the legacy RCP form needs only SSE and is still trampolined.
VI_TEST(spans_replacement_requires_host_features) {
  auto build = [](const HostFeatures& host) {
    auto p = make_patched();
    Guest g(p->base);
    g.fn();
    g.bytes({0x0F, 0x31});  // rdtsc
    g.nop5();
    g.ret();
    g.fn();
    g.bytes({0x0F, 0x01, 0xF9});  // rdtscp
    g.nop5();
    g.ret();
    g.fn();
    g.bytes({0x66, 0x0F, 0x78, 0xC0, 0x08, 0x04});  // extrq xmm0, 8, 4 (AMD APM Vol. 4: 66 0F 78 /0 ib ib)
    g.nop5();
    g.ret();
    g.fn();
    g.ins(ZYDIS_MNEMONIC_VRCPPS, {R(Y(0)), R(Y(1))});
    g.nop5();
    g.ret();
    g.fn();
    g.ins(ZYDIS_MNEMONIC_RCPPS, {R(X(0)), R(X(1))});
    g.nop5();
    g.ret();
    finish(*p, g, PatchPolicy{}, true, host);
    VI_REQUIRE(p->plan.sites.size() == 5);
    return p;
  };
  HostFeatures weak = lunar_lake_like();
  for (const char* f : {"bmi2", "avx", "avx2", "fma", "f16c", "avx_vnni", "vaes", "vpclmulqdq"}) weak.remove(f);
  auto pw = build(weak);
  const PatchMethod want_weak[5] = {PatchMethod::Refused, PatchMethod::Refused, PatchMethod::VehTrap,
                                    PatchMethod::Refused, PatchMethod::Trampoline};
  const char* why_weak[5] = {"bmi2", "bmi2", "bmi2", "avx", ""};
  for (size_t i = 0; i < 5; ++i) {
    const PatchSite& s = pw->plan.sites[i];
    std::printf("    no BMI2/AVX: %-7s -> %s (%s)\n", s.mnemonic.c_str(), std::string(to_string(s.method)).c_str(),
                s.reason.c_str());
    VI_CHECK(s.method == want_weak[i]);
    if (*why_weak[i]) VI_CHECK(s.reason.find(std::string("uses ") + why_weak[i]) != std::string::npos);
  }
  auto pf = build(lunar_lake_like());
  for (const auto& s : pf->plan.sites) VI_CHECK(s.method == PatchMethod::Trampoline);
}

VI_TEST(spans_out_of_rel32_reach_is_an_error) {
  Fx& f = fx();
  auto em = emit_patches(f.p->img, f.p->plan, PatchPolicy{}, f.p->base + (uint64_t{1} << 32), uint64_t{1} << 24);
  VI_REQUIRE(!em.has_value());
  std::printf("    region at +4 GiB: %s\n", em.error().message.c_str());
  VI_CHECK(!rel32_reachable(0x1000, 0x1000 + (uint64_t{1} << 31)));
  VI_CHECK(rel32_reachable(0x1000, 0x1000 + (uint64_t{1} << 31) - 1));
  VI_CHECK(rel32_reachable(uint64_t{1} << 31, 0));
  VI_CHECK(!rel32_reachable((uint64_t{1} << 31) + 1, 0));
  PatchPolicy red;
  red.guest_has_red_zone = true;
  VI_CHECK(!emit_patches(f.p->img, f.p->plan, red, f.p->region, uint64_t{1} << 24).has_value());  // policy mismatch
  VI_CHECK(!emit_patches(f.p->img, f.p->plan, PatchPolicy{}, f.p->region, 16).has_value());       // capacity
}

namespace {

std::string system_ntdll_path() {
  wchar_t sys[MAX_PATH] = {};
  const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
  VI_REQUIRE(n > 0 && n < MAX_PATH);
  std::string ntdll;
  for (const wchar_t* c = sys; *c; ++c) ntdll += static_cast<char>(*c);  // the system directory is ASCII
  return ntdll + "\\ntdll.dll";
}

// Semantic equality of an original instruction (at `oa`) and its re-encoding (at `ra`), operand by operand over ALL
// operands (hidden ones included, so implicit registers and address-size effects such as RCX vs ECX for REP or
// RSI vs ESI for string operands are compared too): same mnemonic, encoding, vector length and prefixes with an
// architectural effect; equal registers, memory shapes and sizes, immediates; relative branch targets, RIP/EIP-relative
// and absolute (no base, no index) memory operands must resolve to the same EFFECTIVE address. Encoding differences
// that do not change semantics are accepted on purpose: rel8 -> rel32, a new disp32, an ignored REX.W (MOVQ m64,
// PMOVMSKB, RDPID), `66 90` -> `90`, or `mov rax, gs:[disp32]` re-encoded as the moffs form with the same address.
// Returns an empty string or the first difference.
bool is_flags_reg(ZydisRegister r) {
  return r == ZYDIS_REGISTER_FLAGS || r == ZYDIS_REGISTER_EFLAGS || r == ZYDIS_REGISTER_RFLAGS;
}

std::string same_semantics(const DecodedInsn& o, uint64_t oa, const DecodedInsn& r, uint64_t ra) {
  // Prefixes with an architectural effect. CS/DS/ES/SS overrides are no-ops in 64-bit mode (and branch hints on
  // Jcc), so emit_relocated drops them; FS/GS must survive.
  constexpr ZydisInstructionAttributes kPrefixes =
      ZYDIS_ATTRIB_HAS_LOCK | ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE |
      ZYDIS_ATTRIB_HAS_BND | ZYDIS_ATTRIB_HAS_XACQUIRE | ZYDIS_ATTRIB_HAS_XRELEASE | ZYDIS_ATTRIB_HAS_NOTRACK |
      ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS;
  if (r.zi.mnemonic != o.zi.mnemonic) return "mnemonic";
  if ((r.zi.attributes & kPrefixes) != (o.zi.attributes & kPrefixes)) return "prefixes";
  if (r.zi.encoding != o.zi.encoding) return "encoding";
  if (r.zi.avx.vector_length != o.zi.avx.vector_length) return "vector length";
  if (r.zi.operand_count != o.zi.operand_count || r.zi.operand_count_visible != o.zi.operand_count_visible)
    return "operand count";
  for (uint8_t i = 0; i < o.zi.operand_count; ++i) {
    const ZydisDecodedOperand &a = o.ops[i], &b = r.ops[i];
    char w[64];
    std::snprintf(w, sizeof w, "operand %u ", i);
    // Visibility is not compared: the accumulator forms (`and rax, imm32` = 48 25, MOV A1 moffs) make an explicit
    // operand implicit without changing what the instruction does.
    if (a.type != b.type) return std::string(w) + "type";
    switch (a.type) {
      case ZYDIS_OPERAND_TYPE_REGISTER:
        if (a.reg.value != b.reg.value && !(is_flags_reg(a.reg.value) && is_flags_reg(b.reg.value)))
          return std::string(w) + "register";
        break;
      case ZYDIS_OPERAND_TYPE_MEMORY: {
        if (a.size != b.size) return std::string(w) + "size";
        if (a.mem.type != b.mem.type || a.mem.segment != b.mem.segment || a.mem.base != b.mem.base ||
            a.mem.index != b.mem.index || a.mem.scale != b.mem.scale)
          return std::string(w) + "memory shape";
        const bool absolute = a.mem.base == ZYDIS_REGISTER_NONE && a.mem.index == ZYDIS_REGISTER_NONE;
        if (a.mem.base == ZYDIS_REGISTER_RIP || a.mem.base == ZYDIS_REGISTER_EIP || absolute) {
          ZyanU64 x = 0, y = 0;
          if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&o.zi, &a, oa, &x)) ||
              !ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&r.zi, &b, ra, &y)) || x != y)
            return std::string(w) + (absolute ? "absolute effective address" : "RIP-relative effective address");
        } else if (a.mem.disp.value != b.mem.disp.value) {
          return std::string(w) + "displacement";
        }
        break;
      }
      case ZYDIS_OPERAND_TYPE_IMMEDIATE:
        if (a.imm.is_relative != b.imm.is_relative) return std::string(w) + "relativeness";
        if (a.imm.is_relative) {
          ZyanU64 x = 0, y = 0;
          if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&o.zi, &a, oa, &x)) ||
              !ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&r.zi, &b, ra, &y)) || x != y)
            return std::string(w) + "branch target";
        } else {
          // Compare the value as the instruction consumes it (sign/zero-extended to the operand width).
          const unsigned bits = o.zi.operand_width ? o.zi.operand_width : 64;
          const uint64_t m = bits >= 64 ? ~uint64_t{0} : ((uint64_t{1} << bits) - 1);
          if ((a.imm.value.u & m) != (b.imm.value.u & m)) return std::string(w) + "immediate";
        }
        break;
      default:
        if (std::memcmp(&a, &b, sizeof a) != 0) return std::string(w) + "other";
        break;
    }
  }
  return {};
}

// Re-encodes `o` (decoded at `a`) at a + delta and compares; empty string = semantically identical.
std::string roundtrip(const Decoder& dec, const DecodedInsn& o, uint64_t a, int64_t delta, std::vector<uint8_t>& out) {
  const uint64_t at = a + static_cast<uint64_t>(delta);
  detail::Asm as(at);
  const auto e = detail::emit_relocated(as, o, a);
  out = as.code();
  DecodedInsn r;
  if (!e) return "emit_relocated: " + e.error().message;
  if (!as.finish() || as.code().empty()) return "empty encoding";
  if (!dec.decode_full(as.code(), at, r)) return "re-encoding does not decode";
  if (r.insn.length != as.code().size()) return "decoded length differs from the emitted length";
  return same_semantics(o, a, r, at);
}

}  // namespace

// The relocation encoder on real compiler output: every instruction of guest_dll's and ntdll's recovered CFG that the
// planner may move into a trampoline (detail::relocatable) is re-encoded 1 GiB above and 1 GiB below its address
// (detail::emit_relocated), decoded back with Zydis and compared semantically with the original.
VI_TEST(spans_relocated_reencoding_roundtrip_real_code) {
  for (const std::string& path : {std::string(VI_GUEST_DLL_PATH), system_ntdll_path()}) {
    auto img = load_image_file(path);
    VI_REQUIRE(img.has_value());
    const Program prog = recover_cfg(*img);
    std::set<uint64_t> addrs;
    for (const auto& f : prog.functions)
      for (const auto& b : f.blocks)
        for (const auto& in : b.insns) addrs.insert(in.address);
    Decoder dec;
    size_t movable = 0, rip_rel = 0, rel_branch = 0, bad = 0;
    std::set<std::string> seen;
    std::vector<uint8_t> enc;
    for (uint64_t a : addrs) {
      DecodedInsn o;
      if (!dec.decode_at(*img, a, o)) continue;
      if (!detail::relocatable(o, a, nullptr)) continue;
      ++movable;
      for (uint8_t i = 0; i < o.zi.operand_count_visible; ++i) {
        rip_rel += o.ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY && o.ops[i].mem.base == ZYDIS_REGISTER_RIP;
        rel_branch += o.ops[i].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && o.ops[i].imm.is_relative;
      }
      for (const int64_t delta : {int64_t{1} << 30, -(int64_t{1} << 30)}) {
        const std::string why = roundtrip(dec, o, a, delta, enc);
        if (why.empty()) continue;
        ++bad;
        // First occurrence of each kind of difference per mnemonic.
        if (seen.insert(why + " " + ZydisMnemonicGetString(o.zi.mnemonic)).second && seen.size() <= 24) {
          DecodedInsn t;
          dec.decode_at(*img, a, t, true);
          std::fprintf(stderr, "    %llx %-36s [%s] -> [%s] delta %+lld: %s\n", (unsigned long long)a,
                       t.insn.text.c_str(), bytes_hex(o.insn.byte_span()).c_str(), bytes_hex(enc).c_str(),
                       (long long)delta, why.c_str());
        }
      }
    }
    const size_t slash = path.find_last_of("/\\");
    std::printf("    %s: %zu instructions, %zu relocatable (%zu RIP-relative, %zu relative branches) re-encoded at "
                "+/-1 GiB, %zu mismatches\n",
                path.substr(slash + 1).c_str(), addrs.size(), movable, rip_rel, rel_branch, bad);
    VI_CHECK(movable > 0);
    VI_CHECK_EQ(bad, size_t{0});
  }
}

// Hand-picked encodings around address size, absolute addressing and segment overrides (Intel SDM Vol. 2A sections 2.1-2.2,
// Table 2-3 SIB "no base, no index" = disp32 sign-extended to 64 bits; 67h = 32-bit address size, zero-extended;
// MOV A1 moffs). Each one is either refused by detail::relocatable or re-encoded with the same semantics.
VI_TEST(spans_relocated_reencoding_edge_encodings) {
  struct E {
    const char* label;
    std::vector<uint8_t> bytes;
  };
  const E cases[] = {
      {"mov rax, gs:[0x30]", {0x65, 0x48, 0x8B, 0x04, 0x25, 0x30, 0x00, 0x00, 0x00}},
      {"mov rax, gs:[-8]", {0x65, 0x48, 0x8B, 0x04, 0x25, 0xF8, 0xFF, 0xFF, 0xFF}},
      {"mov rax, [0xFFFFFFFF80000000]", {0x48, 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x80}},
      {"mov eax, gs:[-16]", {0x65, 0x8B, 0x04, 0x25, 0xF0, 0xFF, 0xFF, 0xFF}},
      {"mov al, fs:[-16]", {0x64, 0x8A, 0x04, 0x25, 0xF0, 0xFF, 0xFF, 0xFF}},
      {"mov gs:[-8], rax", {0x65, 0x48, 0x89, 0x04, 0x25, 0xF8, 0xFF, 0xFF, 0xFF}},
      {"mov rax, [moffs64]", {0x48, 0xA1, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11}},
      {"mov rax, [moffs32 0xFFFFFFF8] (67h)", {0x67, 0x48, 0xA1, 0xF8, 0xFF, 0xFF, 0xFF}},
      {"mov eax, [eip+0x10] (67h)", {0x67, 0x8B, 0x05, 0x10, 0x00, 0x00, 0x00}},
      {"lea rax, [eip+0x10] (67h)", {0x67, 0x48, 0x8D, 0x05, 0x10, 0x00, 0x00, 0x00}},
      {"mov eax, [rip-0x20]", {0x8B, 0x05, 0xE0, 0xFF, 0xFF, 0xFF}},
      {"cmp byte [rip+0x10], 0x7F", {0x80, 0x3D, 0x10, 0x00, 0x00, 0x00, 0x7F}},
      {"rep stosb (67h: edi/ecx)", {0x67, 0xF3, 0xAA}},
      {"lock add [rax], ecx", {0xF0, 0x01, 0x08}},
      {"jrcxz +5", {0xE3, 0x05}},
      {"jmp +0x10 (rel8)", {0xEB, 0x10}},
      {"jnz -0x10 (rel8)", {0x75, 0xF0}},
      {"bnd jmp +0x10", {0xF2, 0xE9, 0x10, 0x00, 0x00, 0x00}},
      {"mov rax, imm64", {0x48, 0xB8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11}},
      {"and rax, -64 (imm32 form)", {0x48, 0x25, 0xC0, 0xFF, 0xFF, 0xFF}},
  };
  Decoder dec;
  const uint64_t base = 0x7FF612340000ull;
  int bad = 0, refused = 0;
  std::vector<uint8_t> enc;
  for (const E& c : cases) {
    DecodedInsn o;
    VI_REQUIRE(dec.decode_full(c.bytes, base, o));
    VI_REQUIRE(o.insn.length == c.bytes.size());
    std::string why_not;
    if (!detail::relocatable(o, base, &why_not)) {
      ++refused;
      std::printf("    %-38s refused: %s\n", c.label, why_not.c_str());
      continue;
    }
    for (const int64_t delta : {int64_t{1} << 30, -(int64_t{1} << 30), int64_t{0x1000}}) {
      const std::string why = roundtrip(dec, o, base, delta, enc);
      if (why.empty()) continue;
      ++bad;
      std::fprintf(stderr, "    %-38s [%s] -> [%s] delta %+lld: %s\n", c.label, bytes_hex(o.insn.byte_span()).c_str(),
                   bytes_hex(enc).c_str(), (long long)delta, why.c_str());
    }
  }
  std::printf("    %zu edge encodings: %d refused, %d semantic mismatches\n", std::size(cases), refused, bad);
  VI_CHECK_EQ(bad, 0);
}

// Real code: guest_dll (MSVC) and the system ntdll.dll. Plan with the Lunar-Lake-like host, emit at a region right
// after the image (not executed), then check spans/branch targets and every relocated instruction.
VI_TEST(spans_real_images_relocate_exactly) {
  for (const std::string& path : {std::string(VI_GUEST_DLL_PATH), system_ntdll_path()}) {
    auto img = load_image_file(path);
    VI_REQUIRE(img.has_value());
    const Program prog = recover_cfg(*img);
    const ScanReport scan = scan_program(*img, prog, lunar_lake_like());
    const PatchPlan plan = plan_patches(*img, prog, scan, PatchPolicy{});
    uint64_t end = img->image_base;
    for (const auto& sg : img->segments)
      if (sg.loadable) end = std::max(end, sg.vaddr + sg.vsize);
    const uint64_t region = (end + 0xFFFF) & ~uint64_t{0xFFFF};
    auto em = emit_patches(*img, plan, PatchPolicy{}, region, plan.region_bytes());
    if (!em) std::fprintf(stderr, "    emit: %s\n", em.error().message.c_str());
    VI_REQUIRE(em.has_value());
    const size_t checked = check_structure(*img, prog, plan, *em, em->region.data());
    const PatchCounts c = plan.counts();
    const size_t slash = path.find_last_of("/\\");
    std::printf("    %s: %llu sites, %llu trampolines (%zu verified), %llu inline, %llu refused\n",
                path.substr(slash + 1).c_str(), (unsigned long long)c.sites, (unsigned long long)c.trampoline, checked,
                (unsigned long long)c.inline_rewrite, (unsigned long long)c.refused);
    VI_CHECK_EQ(checked, static_cast<size_t>(c.trampoline));
    VI_CHECK(c.trampoline > 0);
  }
}
