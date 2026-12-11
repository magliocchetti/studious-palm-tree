// test_bridge_unload: unload() releases the reservation, deletes the function table and removes the vectored
// handlers (SSE4a VEH and the MXCSR fix-up), and leaves other loaded guests working.
#include <windows.h>

#include "bridge_test_util.h"
#include "fault_fixup.h"
#include "seh_calls.h"
#include "vi/recomp/sse4a.h"

using namespace vi::isa_bridge;
namespace recomp = vi::recomp;

namespace {

bool range_free(uint64_t base, uint64_t size) {
  for (uint64_t va = base; va < base + size;) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(va), &mbi, sizeof mbi) != sizeof mbi || mbi.State != MEM_FREE)
      return false;
    va = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
  }
  return true;
}

bool has_function_entry(uint64_t pc) {
  DWORD64 image_base = 0;
  return RtlLookupFunctionEntry(pc, &image_base, nullptr) != nullptr;
}

}  // namespace

VI_TEST(bridge_unload_releases_everything) {
  const HleRegistry hle = bt::standard_hle();
  VI_CHECK(!recomp::sse4a::VehBridge::installed());
  VI_CHECK(!detail::mxcsr_handler_installed());
  GuestModule m = bt::load_or_fail(bt::standard_options(&hle));
  const uint64_t base = m.base(), size = m.reservation_size();
  const uint64_t raise_fn = *m.export_address("g_raise_nested");
  uint64_t trampoline = 0;  // a trampoline address with a function-table entry
  for (const auto& r : m.unwind_ranges())
    if (r.registered && !trampoline) trampoline = r.begin;
  VI_REQUIRE(trampoline != 0);
  VI_CHECK(m.loaded());
  VI_CHECK(!m.regions().empty());
  VI_CHECK(has_function_entry(raise_fn));
  VI_CHECK(has_function_entry(trampoline));
  VI_CHECK(recomp::sse4a::VehBridge::installed());
  VI_CHECK(detail::mxcsr_handler_installed());

  m.unload();
  VI_CHECK(!m.loaded());
  VI_CHECK(m.regions().empty());
  VI_CHECK(range_free(base, size));
  VI_CHECK(!has_function_entry(raise_fn));
  VI_CHECK(!has_function_entry(trampoline));
  VI_CHECK(!recomp::sse4a::VehBridge::installed());
  VI_CHECK(!detail::mxcsr_handler_installed());
  m.unload();  // idempotent
}

VI_TEST(bridge_unload_keeps_other_guests_working) {
  const HleRegistry hle = bt::standard_hle();
  GuestModule a = bt::load_or_fail(bt::standard_options(&hle));
  GuestModule b = bt::load_or_fail(bt::standard_options(&hle));  // preferred base taken by `a`: relocated
  VI_CHECK(b.relocated());
  using U2 = uint64_t (*)(uint64_t, uint64_t);
  const U2 extrq_reg = b.export_fn<U2>("g_extrq_reg");  // VEH-trapped register form
  a.unload();
  VI_CHECK(recomp::sse4a::VehBridge::installed());
  VI_CHECK(detail::mxcsr_handler_installed());
  VI_CHECK_EQ(extrq_reg(0xF0F0, 4 | (4 << 8)), recomp::sse4a::extrq_reg({0xF0F0, 0}, {4 | (4 << 8), 0}).lo);
  b.unload();
  VI_CHECK(!recomp::sse4a::VehBridge::installed());
  VI_CHECK(!detail::mxcsr_handler_installed());
}

namespace {

struct ExtrqRegCall {
  uint64_t (*fn)(uint64_t, uint64_t);
  uint64_t x, ctl, result;
};
void call_extrq_reg(void* p) {
  auto* c = static_cast<ExtrqRegCall*>(p);
  c->result = c->fn(c->x, c->ctl);
}

}  // namespace

VI_TEST(bridge_repeated_unload_spares_a_guest_at_the_same_address) {
  const HleRegistry hle = bt::standard_hle();
  GuestModule a = bt::load_or_fail(bt::standard_options(&hle));
  a.unload();
  GuestModule b = bt::load_or_fail(bt::standard_options(&hle));  // reuses the range `a` released
  VI_REQUIRE(b.base() == a.preferred_base());
  VI_REQUIRE(!b.veh_sites().empty() && b.veh_sites() == a.veh_sites());
  a.unload();  // idempotent: must not unregister `b`'s VEH sites, which sit at the same addresses
  ExtrqRegCall c{b.export_fn<uint64_t (*)(uint64_t, uint64_t)>("g_extrq_reg"), 0xF0F0, 4 | (4 << 8), 0};
  VI_REQUIRE(c.fn != nullptr);
  VI_CHECK_EQ(bt::seh_call(&call_extrq_reg, &c).code, 0u);
  VI_CHECK_EQ(c.result, recomp::sse4a::extrq_reg({0xF0F0, 0}, {4 | (4 << 8), 0}).lo);
}
