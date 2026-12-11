// test_bridge_wx: VirtualQuery over the whole guest reservation finds no page that is both writable and executable,
// and each part of the mapping has the protection the design gives it (code RX, PatchData RW, metadata R).
#include <windows.h>

#include "bridge_test_util.h"

using namespace vi::isa_bridge;
namespace recomp = vi::recomp;

namespace {

DWORD protection_at(uint64_t va) {
  MEMORY_BASIC_INFORMATION mbi{};
  VirtualQuery(reinterpret_cast<const void*>(va), &mbi, sizeof mbi);
  return mbi.State == MEM_COMMIT ? mbi.Protect : 0;
}

bool executable(DWORD p) {
  return p & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
}
bool writable(DWORD p) { return p & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY); }

}  // namespace

VI_TEST(bridge_no_page_is_writable_and_executable) {
  const HleRegistry hle = bt::standard_hle();
  for (PatchMode mode : {PatchMode::Patch, PatchMode::VehOnly, PatchMode::None}) {
    LoadOptions o = bt::standard_options(&hle);
    o.mode = mode;
    GuestModule m = bt::load_or_fail(o);
    size_t committed = 0, exec = 0;
    for (uint64_t va = m.base(); va < m.base() + m.reservation_size();) {
      MEMORY_BASIC_INFORMATION mbi{};
      VI_REQUIRE(VirtualQuery(reinterpret_cast<const void*>(va), &mbi, sizeof mbi) == sizeof mbi);
      if (mbi.State == MEM_COMMIT) {
        ++committed;
        exec += executable(mbi.Protect);
        VI_CHECK(!(executable(mbi.Protect) && writable(mbi.Protect)));
      }
      va = reinterpret_cast<uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
    }
    VI_CHECK(committed > 0 && exec > 0);

    const recomp::Image& img = m.image();
    VI_CHECK_EQ(protection_at(m.base()), static_cast<DWORD>(PAGE_READONLY));  // headers
    for (const auto& s : img.sections) {
      const DWORD want = (s.raw_flags & IMAGE_SCN_MEM_EXECUTE) ? PAGE_EXECUTE_READ
                         : (s.raw_flags & IMAGE_SCN_MEM_WRITE) ? PAGE_READWRITE
                                                               : PAGE_READONLY;
      VI_CHECK_EQ(protection_at(s.vaddr), want);
    }
    for (const auto& r : m.imports())
      if (r.binding == ImportBinding::Stub) VI_CHECK_EQ(protection_at(r.target), static_cast<DWORD>(PAGE_EXECUTE_READ));
    if (mode == PatchMode::Patch) {
      VI_REQUIRE(!m.patches().trampolines.empty());
      for (const auto& t : m.patches().trampolines) {
        VI_CHECK_EQ(protection_at(t.begin), static_cast<DWORD>(PAGE_EXECUTE_READ));
        VI_CHECK_EQ(protection_at(t.end - 1), static_cast<DWORD>(PAGE_EXECUTE_READ));
      }
      VI_CHECK_EQ(protection_at(reinterpret_cast<uint64_t>(m.patch_data())), static_cast<DWORD>(PAGE_READWRITE));
      // Patched image bytes stay in RX .text: the jmp at each span start.
      for (const auto& w : m.patches().image_writes)
        VI_CHECK_EQ(protection_at(w.address), static_cast<DWORD>(PAGE_EXECUTE_READ));
    }
  }
}
