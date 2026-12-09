#include <windows.h>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <utility>

#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/runtime/guest_memory.h"

using namespace vi::runtime;

extern "C" unsigned long vi_test_try_write_u32(volatile uint32_t* p, uint32_t v);
extern "C" unsigned long vi_test_try_read_u32(const volatile uint32_t* p, uint32_t* out);
extern "C" int vi_test_return_seven();

namespace {
constexpr uint64_t KiB = 1024, MiB = 1024 * KiB;

uint32_t* at(uint64_t a) { return reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(a)); }

MEMORY_BASIC_INFORMATION query(uint64_t a) {
  MEMORY_BASIC_INFORMATION m{};
  VirtualQuery(reinterpret_cast<void*>(static_cast<uintptr_t>(a)), &m, sizeof m);
  return m;
}

GuestAddressSpace reserve_or_fail(uint64_t base, uint64_t size) {
  auto r = GuestAddressSpace::reserve(base, size);
  if (!r) throw std::runtime_error("reserve failed: " + std::to_string(r.error()));
  return std::move(*r);
}
}  // namespace

VI_TEST(guest_reserve_at_fixed_high_address) {
  VI_CHECK(kDefaultGuestBase < user_address_max());
  auto g = reserve_or_fail(kDefaultGuestBase, 64 * MiB);
  VI_CHECK(g.valid());
  VI_CHECK_EQ(g.size(), 64 * MiB);
  VI_CHECK_EQ(g.base() % allocation_granularity(), uint64_t{0});
  VI_INFO("guest space at 0x%llx (requested 0x%llx, at_requested=%d)", static_cast<unsigned long long>(g.base()),
          static_cast<unsigned long long>(g.requested_base()), g.at_requested_base() ? 1 : 0);
  VI_CHECK_EQ(g.requested_base(), kDefaultGuestBase);
  if (!g.at_requested_base()) {
    // Fallback is only legitimate if something really occupies part of the requested range.
    bool occupied = false;
    for (uint64_t a = kDefaultGuestBase; a < kDefaultGuestBase + 64 * MiB; a += 64 * KiB)
      occupied = occupied || query(a).State != MEM_FREE;
    VI_CHECK(occupied);
  }
  const auto rs = g.regions();
  VI_REQUIRE(rs.size() == 1);
  VI_CHECK(rs[0].kind == RegionKind::Placeholder);
  const auto m = query(g.base());
  VI_CHECK_EQ(m.State, static_cast<DWORD>(MEM_RESERVE));
  // A placeholder is not accessible.
  uint32_t v = 0;
  VI_CHECK_EQ(vi_test_try_read_u32(at(g.base()), &v), static_cast<unsigned long>(EXCEPTION_ACCESS_VIOLATION));
}

VI_TEST(guest_reserve_collision_falls_back) {
  auto a = reserve_or_fail(kDefaultGuestBase + 64 * MiB, 4 * MiB);
  auto b = GuestAddressSpace::reserve(a.base(), 4 * MiB, /*allow_fallback=*/true);
  VI_REQUIRE(b.has_value());
  VI_CHECK(b->base() != a.base());
  VI_CHECK(!b->at_requested_base());
  VI_CHECK(b->base() >= a.base());  // fallback 1 searches at/above the preferred base first
  auto c = GuestAddressSpace::reserve(a.base(), 4 * MiB, /*allow_fallback=*/false);
  VI_CHECK(!c.has_value());
}

VI_TEST(guest_commit_write_read_protect_access_violation) {
  auto g = reserve_or_fail(kDefaultGuestBase, 16 * MiB);
  const uint64_t addr = g.base() + 1 * MiB;
  void* p = g.allocate(addr, 256 * KiB, PAGE_READWRITE);
  VI_REQUIRE(p == reinterpret_cast<void*>(static_cast<uintptr_t>(addr)));  // exactly the fixed address
  auto* words = static_cast<uint32_t*>(p);
  for (uint32_t i = 0; i < 256 * KiB / 4; ++i) words[i] = i * 2654435761u;
  bool same = true;
  for (uint32_t i = 0; i < 256 * KiB / 4; ++i) same = same && words[i] == i * 2654435761u;
  VI_CHECK(same);
  // Read-only: reads still work, writes raise EXCEPTION_ACCESS_VIOLATION.
  uint32_t old = 0;
  VI_REQUIRE(g.protect(addr, 64 * KiB, PAGE_READONLY, &old));
  VI_CHECK_EQ(old, static_cast<uint32_t>(PAGE_READWRITE));
  VI_CHECK_EQ(vi_test_try_write_u32(at(addr + 4096), 1), static_cast<unsigned long>(EXCEPTION_ACCESS_VIOLATION));
  uint32_t v = 0;
  VI_CHECK_EQ(vi_test_try_read_u32(at(addr + 4096), &v), 0ul);
  VI_CHECK_EQ(v, 1024u * 2654435761u);
  VI_CHECK_EQ(vi_test_try_write_u32(at(addr + 64 * KiB), 5), 0ul);  // outside the protected sub-range
  VI_REQUIRE(g.protect(addr, 64 * KiB, PAGE_READWRITE));
  VI_CHECK_EQ(vi_test_try_write_u32(at(addr + 4096), 9), 0ul);
  VI_CHECK_EQ(*at(addr + 4096), 9u);
  // Neighbouring placeholder space stays inaccessible.
  VI_CHECK_EQ(vi_test_try_write_u32(at(addr - 64 * KiB), 1), static_cast<unsigned long>(EXCEPTION_ACCESS_VIOLATION));
  VI_CHECK_EQ(g.regions().size(), size_t{3});  // placeholder | private | placeholder
  // Release -> placeholder again, coalesced back into a single region.
  VI_REQUIRE(g.release(addr));
  VI_CHECK_EQ(g.regions().size(), size_t{1});
  VI_CHECK_EQ(vi_test_try_read_u32(at(addr), &v), static_cast<unsigned long>(EXCEPTION_ACCESS_VIOLATION));
  // The same range can be allocated again.
  VI_CHECK(g.allocate(addr, 256 * KiB, PAGE_READWRITE) != nullptr);
}

VI_TEST(guest_reserve_only_then_page_commit) {
  auto g = reserve_or_fail(kDefaultGuestBase, 4 * MiB);
  const uint64_t addr = g.base() + 128 * KiB;
  VI_REQUIRE(g.allocate(addr, 128 * KiB, PAGE_NOACCESS, /*commit=*/false) != nullptr);
  VI_CHECK_EQ(query(addr).State, static_cast<DWORD>(MEM_RESERVE));
  VI_CHECK_EQ(vi_test_try_write_u32(at(addr + 8192), 1), static_cast<unsigned long>(EXCEPTION_ACCESS_VIOLATION));
  VI_REQUIRE(g.commit(addr + 8192, 4096, PAGE_READWRITE));  // 4 KiB granular inside the private region
  VI_CHECK_EQ(vi_test_try_write_u32(at(addr + 8192), 77), 0ul);
  VI_CHECK_EQ(vi_test_try_write_u32(at(addr + 12288), 1), static_cast<unsigned long>(EXCEPTION_ACCESS_VIOLATION));
  VI_REQUIRE(g.decommit(addr + 8192, 4096));
  VI_CHECK_EQ(vi_test_try_write_u32(at(addr + 8192), 1), static_cast<unsigned long>(EXCEPTION_ACCESS_VIOLATION));
  // Invalid operations are rejected without side effects.
  VI_CHECK(!g.commit(g.base(), 4096, PAGE_READWRITE));               // placeholder, not private
  VI_CHECK(!g.split(addr + 4096, 64 * KiB));                         // misaligned
  VI_CHECK(g.allocate(addr, 64 * KiB, PAGE_READWRITE) == nullptr);   // already private
  VI_CHECK(!g.release(addr + 64 * KiB));                             // not a region start
  VI_CHECK(g.last_error() != 0);
}

// Adversarial ranges: a length that makes addr + len wrap around 2^64 back into the region must be rejected by the
// library's own range check (ERROR_INVALID_ADDRESS) instead of being forwarded to VirtualAlloc/VirtualProtect/VirtualFree.
VI_TEST(guest_range_checks_reject_wrapping_and_straddling_lengths) {
  auto g = reserve_or_fail(kDefaultGuestBase, 4 * MiB);
  const uint64_t addr = g.base() + 128 * KiB;
  VI_REQUIRE(g.allocate(addr, 128 * KiB, PAGE_NOACCESS, /*commit=*/false) != nullptr);
  const uint64_t wrap = ~uint64_t{0} - 4095;  // (addr + 8192) + wrap == addr + 4096 (mod 2^64): inside the region
  VI_CHECK(!g.commit(addr + 8192, wrap, PAGE_READWRITE));
  VI_CHECK_EQ(g.last_error(), static_cast<uint32_t>(ERROR_INVALID_ADDRESS));
  VI_CHECK(!g.protect(addr + 8192, wrap, PAGE_READONLY));
  VI_CHECK_EQ(g.last_error(), static_cast<uint32_t>(ERROR_INVALID_ADDRESS));
  VI_CHECK(!g.decommit(addr + 8192, wrap));
  VI_CHECK_EQ(g.last_error(), static_cast<uint32_t>(ERROR_INVALID_ADDRESS));
  // Straddling the end of the private region, and beyond the end of the whole space.
  VI_CHECK(!g.commit(addr + 124 * KiB, 8 * KiB, PAGE_READWRITE));
  VI_CHECK_EQ(g.last_error(), static_cast<uint32_t>(ERROR_INVALID_ADDRESS));
  VI_CHECK(!g.commit(g.base() + g.size() + 4096, 4096, PAGE_READWRITE));
  VI_CHECK(!g.split(g.base(), ~uint64_t{0} & ~(64 * KiB - 1)));
  // Nothing was committed by the rejected calls; an exact-fit commit still works.
  VI_CHECK_EQ(query(addr + 8192).State, static_cast<DWORD>(MEM_RESERVE));
  VI_CHECK(g.commit(addr, 128 * KiB, PAGE_READWRITE));
  VI_CHECK_EQ(vi_test_try_write_u32(at(addr + 128 * KiB - 4), 3), 0ul);
}

VI_TEST(guest_placeholder_split_and_fixed_section_views) {
  auto g = reserve_or_fail(kDefaultGuestBase, 8 * MiB);
  VI_REQUIRE(g.split(g.base() + 1 * MiB, 1 * MiB));
  VI_CHECK_EQ(g.regions().size(), size_t{3});
  // A 128 KiB pagefile-backed section mapped twice at fixed guest addresses: writes through one alias are visible
  // through the other (same physical pages).
  HANDLE sec = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 128 * KiB, nullptr);
  VI_REQUIRE(sec != nullptr);
  const uint64_t a1 = g.base() + 1 * MiB;  // inside the split-off placeholder
  const uint64_t a2 = g.base() + 4 * MiB;  // carved on demand
  void* v1 = g.map_view(sec, 0, a1, 128 * KiB, PAGE_READWRITE);
  void* v2 = g.map_view(sec, 0, a2, 128 * KiB, PAGE_READWRITE);
  VI_CHECK(v1 == reinterpret_cast<void*>(static_cast<uintptr_t>(a1)));
  VI_CHECK(v2 == reinterpret_cast<void*>(static_cast<uintptr_t>(a2)));
  if (v1 && v2) {
    *at(a1 + 100) = 0xC0FFEEu;
    VI_CHECK_EQ(*at(a2 + 100), 0xC0FFEEu);
    *at(a2 + 64 * KiB) = 0xBEEFu;
    VI_CHECK_EQ(*at(a1 + 64 * KiB), 0xBEEFu);
    VI_CHECK_EQ(query(a1).Type, static_cast<DWORD>(MEM_MAPPED));
    // Second half of the section at an offset view.
    void* v3 = g.map_view(sec, 64 * KiB, g.base() + 6 * MiB, 64 * KiB, PAGE_READONLY);
    VI_REQUIRE(v3 != nullptr);
    VI_CHECK_EQ(*at(g.base() + 6 * MiB), 0xBEEFu);
    VI_CHECK_EQ(vi_test_try_write_u32(at(g.base() + 6 * MiB), 1), static_cast<unsigned long>(EXCEPTION_ACCESS_VIOLATION));
    VI_CHECK(g.release(g.base() + 6 * MiB));
    VI_CHECK(g.release(a2));
    VI_CHECK(g.release(a1));
  }
  CloseHandle(sec);
  // Everything back to placeholders and coalesced (adjacent placeholders merged).
  const auto rs = g.regions();
  VI_CHECK_EQ(rs.size(), size_t{1});
  for (const auto& r : rs) VI_CHECK(r.kind == RegionKind::Placeholder);
}

VI_TEST(guest_space_destruction_releases_everything) {
  uint64_t base = 0;
  {
    auto g = reserve_or_fail(kDefaultGuestBase, 4 * MiB);
    base = g.base();
    VI_REQUIRE(g.allocate(base, 64 * KiB, PAGE_READWRITE) != nullptr);
    HANDLE sec = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 64 * KiB, nullptr);
    VI_REQUIRE(sec != nullptr);
    VI_CHECK(g.map_view(sec, 0, base + 1 * MiB, 64 * KiB, PAGE_READWRITE) != nullptr);
    CloseHandle(sec);  // the view keeps the section alive
    GuestAddressSpace moved = std::move(g);
    VI_CHECK(!g.valid());
    VI_CHECK(moved.valid());
  }
  VI_CHECK_EQ(query(base).State, static_cast<DWORD>(MEM_FREE));
  VI_CHECK_EQ(query(base + 1 * MiB).State, static_cast<DWORD>(MEM_FREE));
  VI_CHECK_EQ(query(base + 2 * MiB).State, static_cast<DWORD>(MEM_FREE));
}

VI_TEST(guest_large_page_query_consistent) {
  const LargePageInfo lp = query_large_pages();
  if (lp.minimum) VI_CHECK((lp.minimum & (lp.minimum - 1)) == 0 && lp.minimum >= 2 * MiB);
  if (lp.privilege_enabled) VI_CHECK(lp.privilege_present);
  VI_CHECK_EQ(lp.usable(), lp.minimum != 0 && lp.privilege_enabled);
  VI_INFO("large pages: minimum=%zu present=%d enabled=%d", lp.minimum, lp.privilege_present ? 1 : 0,
          lp.privilege_enabled ? 1 : 0);
}

VI_TEST(code_cave_within_rel32_reach_and_executes) {
  const uint64_t target = reinterpret_cast<uint64_t>(&vi_test_return_seven);
  const auto free_at = find_free_near(target, 4096);
  VI_REQUIRE(free_at.has_value());
  VI_CHECK(rel32_reachable(target, *free_at, 64 * KiB));
  VI_CHECK_EQ(query(*free_at).State, static_cast<DWORD>(MEM_FREE));
  const int64_t dist = static_cast<int64_t>(*free_at - target);
  VI_CHECK(dist > -(int64_t{1} << 31) && dist < (int64_t{1} << 31));

  auto cave = allocate_code_cave(target, 4096);
  VI_REQUIRE(cave.has_value());
  VI_CHECK(rel32_reachable(target, cave->address(), cave->size()));
  VI_CHECK(rel32_reachable(cave->address() + cave->size(), target));
  auto* code = static_cast<uint8_t*>(cave->data());
  // [0]  mov eax, 42 ; ret
  const uint8_t ret42[] = {0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3};
  std::memcpy(code, ret42, sizeof ret42);
  // [16] jmp rel32 -> vi_test_return_seven (the trampoline shape the recompiler patches in)
  const uint64_t jmp_at = cave->address() + 16;
  const int64_t rel = static_cast<int64_t>(target) - static_cast<int64_t>(jmp_at + 5);
  VI_REQUIRE(rel >= INT32_MIN && rel <= INT32_MAX);
  const int32_t rel32 = static_cast<int32_t>(rel);
  code[16] = 0xE9;
  std::memcpy(code + 17, &rel32, 4);
  VI_REQUIRE(cave->set_protection(PAGE_EXECUTE_READ));  // W^X flip + I-cache flush
  using Fn = int (*)();
  VI_CHECK_EQ(reinterpret_cast<Fn>(code)(), 42);
  VI_CHECK_EQ(reinterpret_cast<Fn>(code + 16)(), 7);
  VI_CHECK_EQ(vi_test_try_write_u32(reinterpret_cast<uint32_t*>(code + 32), 1), static_cast<unsigned long>(EXCEPTION_ACCESS_VIOLATION));
  // Not reachable: an address 4 GiB away.
  VI_CHECK(!rel32_reachable(target, target + (uint64_t{4} << 30)));
}
