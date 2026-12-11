// test_bridge_unwind_trampolines: at every trampoline instruction boundary, RtlLookupFunctionEntry + RtlVirtualUnwind
// (winnt.h:23902/23931) recover exactly the guest caller's state (RIP, RSP, every nonvolatile GPR and XMM6-15) that
// the guest function's own unwind data gives at the span's original location. Then real faults: an RCP/RSQRT memory
// operand that faults inside the replacement's kTempMxcsr window unwinds to the host with the same MXCSR as the
// unpatched native instruction.
#include <windows.h>

#include <cstdio>
#include <vector>

#include "bridge_test_util.h"
#include "fault_fixup.h"
#include "seh_calls.h"
#include "vi/isa_bridge/eh_guard.h"
#include "vi/recomp/decoder.h"

using namespace vi::isa_bridge;
namespace recomp = vi::recomp;

namespace {

GuestModule load(PatchMode mode) {
  static const HleRegistry hle = bt::standard_hle();
  LoadOptions o = bt::standard_options(&hle);
  o.mode = mode;
  return bt::load_or_fail(o);
}

// Depth (bytes below the guest RSP) before the instruction at offset `o` runs, from TrampolineInfo's layout fields
// alone (patcher.h): an oracle independent of the bridge's decoder-based ranges.
uint32_t expected_depth(const recomp::TrampolineInfo& t, uint32_t o) {
  const uint32_t K = t.stack_bytes, f = t.saves_flags ? 8u : 0u;
  if (K == 0 || o < t.alloc_end || o >= t.epilog_end) return 0;
  if (o < t.prolog_size) return K - f;
  if (o < t.epilog_begin) return K;
  if (!f) return K;
  return o == t.epilog_begin ? K : K - f;  // after `popfq` only the LEA is left
}

DWORD64* gpr(CONTEXT& c, unsigned i) { return &c.Rax + i; }

bool same_caller_state(const CONTEXT& a, const CONTEXT& b) {
  bool ok = a.Rip == b.Rip && a.Rsp == b.Rsp;
  for (unsigned r : {3u, 5u, 6u, 7u, 12u, 13u, 14u, 15u}) ok &= *gpr(const_cast<CONTEXT&>(a), r) == *gpr(const_cast<CONTEXT&>(b), r);
  for (unsigned x = 6; x < 16; ++x)
    ok &= a.FltSave.XmmRegisters[x].Low == b.FltSave.XmmRegisters[x].Low &&
          a.FltSave.XmmRegisters[x].High == b.FltSave.XmmRegisters[x].High;
  return ok;
}

}  // namespace

VI_TEST(bridge_unwind_every_trampoline_boundary) {
  GuestModule m = load(PatchMode::Patch);
  auto eh = EhIndex::build(m.image());
  VI_REQUIRE(eh.has_value());
  const auto& tramps = m.patches().trampolines;
  VI_REQUIRE(!tramps.empty());
  // A synthetic guest stack of random words: both unwinds read the same memory, so any disagreement is the unwind
  // data's fault.
  std::vector<uint64_t> stack(16384);
  bt::SplitMix64 g{0xB1D1F0A1};
  for (auto& w : stack) w = g.next();
  const uint64_t guest_rsp = (reinterpret_cast<uint64_t>(stack.data()) + 8 * stack.size() / 2) & ~uint64_t{15};
  recomp::Decoder dec;
  size_t boundaries = 0, framed = 0, with_entry = 0;
  for (const auto& t : tramps) {
    const UnwindEntry* e = eh->entry_for(t.span_begin);
    CONTEXT init{};
    for (unsigned r = 0; r < 16; ++r) *gpr(init, r) = g.next();
    for (unsigned x = 0; x < 16; ++x) init.FltSave.XmmRegisters[x] = {g.next(), static_cast<LONGLONG>(g.next())};
    if (e && e->frame_register) *gpr(init, e->frame_register) = guest_rsp + 16ull * e->frame_offset;
    CONTEXT ref = init;
    ref.Rsp = guest_rsp;
    ref.Rip = t.span_end;  // the guest's own unwind data, at the first original instruction after the span
    bool ref_entry = false;
    VI_REQUIRE(bt::unwind_one(&ref, &ref_entry));
    VI_CHECK_EQ(ref_entry, e != nullptr);
    for (uint64_t pc = t.begin; pc < t.end;) {
      recomp::DecodedInsn d;
      VI_REQUIRE(dec.decode_full({reinterpret_cast<const uint8_t*>(pc), static_cast<size_t>(t.end - pc)}, pc, d));
      const uint32_t depth = expected_depth(t, static_cast<uint32_t>(pc - t.begin));
      const UnwindRange* range = nullptr;
      for (const auto& r : m.unwind_ranges())
        if (pc >= r.begin && pc < r.end) range = &r;
      VI_REQUIRE(range != nullptr);
      VI_CHECK_EQ(range->depth, depth);
      CONTEXT c = init;
      c.Rip = pc;
      c.Rsp = guest_rsp - depth;
      bool had_entry = false;
      const bool ok = bt::unwind_one(&c, &had_entry);
      VI_CHECK(ok);
      VI_CHECK_EQ(had_entry, range->registered);
      const bool same = ok && same_caller_state(c, ref);
      if (!same)
        std::printf("  mismatch at trampoline %s +0x%llx (site %s, depth %u): rip %llx vs %llx, rsp %llx vs %llx\n",
                    recomp::hex_addr(t.begin).c_str(), static_cast<unsigned long long>(pc - t.begin),
                    recomp::hex_addr(t.site).c_str(), depth, static_cast<unsigned long long>(c.Rip),
                    static_cast<unsigned long long>(ref.Rip), static_cast<unsigned long long>(c.Rsp),
                    static_cast<unsigned long long>(ref.Rsp));
      VI_CHECK(same);
      ++boundaries;
      framed += depth > 0;
      with_entry += e != nullptr;
      pc += d.insn.length;
    }
  }
  std::printf("  %zu trampolines, %zu instruction boundaries (%zu inside a frame, %zu in functions with .pdata)\n",
              tramps.size(), boundaries, framed, with_entry);
  // The guest covers leaf functions, SAVE_NONVOL/SAVE_XMM128/ALLOC_LARGE, a frame pointer and PUSH_NONVOL frames.
  VI_CHECK(framed > 0 && with_entry > 0);
}

namespace {

struct RcpCall {
  void (*fn)(const float*, float*);
  const float* in;
  float* out;
};
void call_rcp(void* p) {
  auto* c = static_cast<RcpCall*>(p);
  c->fn(c->in, c->out);
}

}  // namespace

VI_TEST(bridge_faulting_rcp_operand_restores_guest_mxcsr) {
  GuestModule native = load(PatchMode::None);
  GuestModule patched = load(PatchMode::Patch);
  VI_REQUIRE(!patched.mxcsr_windows().empty());
  VI_CHECK(detail::mxcsr_handler_installed());
  // A 16-byte aligned address that faults: a reserved, never committed page.
  void* bad = VirtualAlloc(nullptr, 1 << 16, MEM_RESERVE, PAGE_NOACCESS);
  VI_REQUIRE(bad != nullptr);
  float out[4] = {};
  // Guest MXCSR: round-up, DAZ, the IE sticky flag; all exceptions masked.
  constexpr unsigned kGuestMxcsr = 0x1F80u | 0x4000u | 0x0040u | 0x0001u;
  for (const char* name : {"g_rcp_ps", "g_rsqrt_ps", "g_rcp_ss", "gf_frame_rcp"}) {
    unsigned after[2] = {};
    uint64_t where[2] = {};
    const GuestModule* mods[2] = {&native, &patched};
    for (int k = 0; k < 2; ++k) {
      RcpCall c{mods[k]->export_fn<void (*)(const float*, float*)>(name), static_cast<const float*>(bad), out};
      VI_REQUIRE(c.fn != nullptr);
      _mm_setcsr(kGuestMxcsr);
      const bt::SehResult r = bt::seh_call(&call_rcp, &c);
      _mm_setcsr(0x1F80);
      VI_CHECK_EQ(r.code, static_cast<uint32_t>(EXCEPTION_ACCESS_VIOLATION));
      after[k] = r.mxcsr_after;
      where[k] = r.address;
    }
    bool in_window = false;
    for (const auto& w : patched.mxcsr_windows()) in_window |= where[1] >= w.begin && where[1] < w.end;
    std::printf("  %s: native fault -> MXCSR 0x%04X, patched fault at %s (in an MXCSR window: %d) -> MXCSR 0x%04X\n",
                name, after[0], recomp::hex_addr(where[1]).c_str(), in_window ? 1 : 0, after[1]);
    VI_CHECK(in_window);
    VI_CHECK_EQ(after[1], after[0]);
    VI_CHECK_EQ(after[1], kGuestMxcsr);
  }
  VirtualFree(bad, 0, MEM_RELEASE);
}
