// test_bridge_seh: a guest RaiseException is caught by a host __try/__except across guest frames (the .pdata
// registration works), guest __try/__except still catch their own faults after patching, and the EH guard
// (include/vi/isa_bridge/eh_guard.h) keeps trampolines away from guarded scopes, continuation targets and
// functions with other language handlers.
#include <windows.h>

#include <cstdio>

#include "bridge_test_util.h"
#include "seh_calls.h"
#include "vi/isa_bridge/eh_guard.h"

using namespace vi::isa_bridge;
namespace recomp = vi::recomp;
using recomp::PatchKind;
using recomp::PatchMethod;

namespace {

GuestModule load() {
  static const HleRegistry hle = bt::standard_hle();
  return bt::load_or_fail(bt::standard_options(&hle));
}

struct RaiseCall {
  int (*fn)(uint32_t, int);
  int depth;
};
constexpr uint32_t kGuestCode = 0xE0001234;
void call_raise(void* p) {
  auto* c = static_cast<RaiseCall*>(p);
  c->fn(kGuestCode, c->depth);
}

// The site inside the guest function `fn` (its .pdata entry), or nullptr.
const recomp::PatchSite* site_in(const GuestModule& m, const EhIndex& eh, const char* fn, PatchKind kind) {
  const auto a = m.export_address(fn);
  if (!a) return nullptr;
  const UnwindEntry* e = eh.entry_for(*a);
  for (const auto& s : m.plan().sites)
    if (s.kind == kind && (e ? (s.address >= e->begin && s.address < e->end) : s.function == *a)) return &s;
  return nullptr;
}

}  // namespace

VI_TEST(bridge_host_catches_guest_raise_across_guest_frames) {
  for (PatchMode mode : {PatchMode::Patch, PatchMode::None}) {
    static const HleRegistry hle = bt::standard_hle();
    LoadOptions o = bt::standard_options(&hle);
    o.mode = mode;
    GuestModule m = bt::load_or_fail(o);
    VI_CHECK(m.function_table_entries() > 0);
    for (int depth : {0, 1, 6}) {
      RaiseCall c{m.export_fn<int (*)(uint32_t, int)>("g_raise_nested"), depth};
      VI_REQUIRE(c.fn != nullptr);
      const bt::SehResult r = bt::seh_call(&call_raise, &c);
      VI_CHECK_EQ(r.code, kGuestCode);
    }
  }
}

VI_TEST(bridge_guest_try_except_still_catches) {
  GuestModule m = load();
  auto eh = EhIndex::build(m.image());
  VI_REQUIRE(eh.has_value());
  void* bad = VirtualAlloc(nullptr, 1 << 16, MEM_RESERVE, PAGE_NOACCESS);
  VI_REQUIRE(bad != nullptr);
  alignas(16) float in[4] = {1, 2, 4, 8};
  float out[4] = {};

  // RCPPS memory form inside __try: refused by rule 4, the native instruction faults into the guest's __except.
  const recomp::PatchSite* rcp = site_in(m, *eh, "g_seh_rcp", PatchKind::Rcp);
  VI_REQUIRE(rcp != nullptr);
  VI_CHECK(rcp->method == PatchMethod::Refused);
  VI_CHECK(rcp->reason.rfind("eh: ", 0) == 0 && rcp->reason.find("__try scope") != std::string::npos);
  const auto seh_rcp = m.export_fn<int (*)(const float*, float*)>("g_seh_rcp");
  VI_CHECK_EQ(seh_rcp(static_cast<const float*>(bad), out), -1);
  VI_CHECK_EQ(seh_rcp(in, out), 0);

  // RDTSC inside __try: nothing in its trampoline can fault, so it stays patched; the guest's own store faults.
  const recomp::PatchSite* tsc = site_in(m, *eh, "g_seh_rdtsc", PatchKind::Rdtsc);
  VI_REQUIRE(tsc != nullptr);
  VI_CHECK(tsc->method == PatchMethod::Trampoline);
  VI_CHECK(span_cannot_fault(m.image(), *tsc));
  const auto seh_rdtsc = m.export_fn<int64_t (*)(volatile int64_t*)>("g_seh_rdtsc");
  VI_CHECK_EQ(seh_rdtsc(nullptr), int64_t{-1});
  volatile int64_t sink = 0;
  VI_CHECK(seh_rdtsc(&sink) >= 0);

  const auto seh_filter = m.export_fn<int (*)(volatile int*)>("g_seh_filter");
  VI_CHECK_EQ(seh_filter(nullptr), -2);
  VirtualFree(bad, 0, MEM_RELEASE);
}

VI_TEST(bridge_eh_index_parses_scope_tables) {
  GuestModule m = load();
  auto eh = EhIndex::build(m.image());
  VI_REQUIRE(eh.has_value());
  for (const char* fn : {"g_seh_rcp", "g_seh_rdtsc", "g_seh_filter"}) {
    const UnwindEntry* e = eh->entry_for(*m.export_address(fn));
    VI_REQUIRE(e != nullptr);
    VI_CHECK(e->handler == HandlerKind::CSpecific);
    VI_CHECK_EQ(e->handler_name, std::string("__C_specific_handler"));
    VI_REQUIRE(!e->scopes.empty());
    for (const auto& s : e->scopes) {
      VI_CHECK(s.begin >= e->begin && s.end <= e->end && s.begin < s.end);
      VI_CHECK(s.jump_target >= e->begin && s.jump_target < e->end);  // __except blocks live in the function
      VI_CHECK(eh->eh_targets().count(s.jump_target) == 1);
    }
  }
  // g_seh_filter's filter is a funclet (HandlerAddress != EXCEPTION_EXECUTE_HANDLER), recorded as a target too.
  const UnwindEntry* f = eh->entry_for(*m.export_address("g_seh_filter"));
  VI_CHECK(f->scopes.front().handler > 1 && eh->eh_targets().count(f->scopes.front().handler) == 1);
  // A handler that is not __C_specific_handler: every span in that function is refused (rule 3).
  const UnwindEntry* o = eh->entry_for(*m.export_address("gf_other_handler"));
  VI_REQUIRE(o != nullptr);
  VI_CHECK(o->handler == HandlerKind::Other);
  const recomp::PatchSite* s = site_in(m, *eh, "gf_other_handler", PatchKind::Rdtsc);
  VI_REQUIRE(s != nullptr);
  VI_CHECK(s->method == PatchMethod::Refused);
  VI_CHECK(s->reason.find("other than __C_specific_handler") != std::string::npos);
}

VI_TEST(bridge_eh_guard_keeps_continuation_targets_out_of_spans) {
  GuestModule m = load();
  auto eh = EhIndex::build(m.image());
  VI_REQUIRE(eh.has_value());
  // Rule 1 on every trampoline: a continuation target strictly inside the span refuses it (EXTRQ/INSERTQ fall back to
  // the VEH); one at the span start is harmless (resuming there takes the jmp into the trampoline).
  size_t checked = 0;
  for (const auto& site : m.plan().sites) {
    if (site.method != PatchMethod::Trampoline) continue;
    recomp::PatchPlan at_start = m.plan();
    EhIndex x = *eh;
    x.add_eh_target(site.span_begin);
    VI_CHECK_EQ(apply_eh_guard(at_start, m.image(), x, {}), size_t{0});
    recomp::PatchPlan inside = m.plan();
    EhIndex y = *eh;
    y.add_eh_target(site.span_begin + 1);
    VI_CHECK_EQ(apply_eh_guard(inside, m.image(), y, {}), size_t{1});
    for (const auto& s : inside.sites) {
      if (s.address != site.address) continue;
      const bool sse4a = s.kind == PatchKind::Extrq || s.kind == PatchKind::Insertq;
      VI_CHECK(s.method == (sse4a ? PatchMethod::VehTrap : PatchMethod::Refused));
      VI_CHECK(s.reason.find("continuation") != std::string::npos);
    }
    ++checked;
  }
  VI_CHECK(checked >= 8);
}
