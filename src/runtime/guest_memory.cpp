#include "vi/runtime/guest_memory.h"

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <utility>

#include "vi/core/log.h"

namespace vi::runtime {
namespace {

// VirtualAlloc2 / MapViewOfFile3 / UnmapViewOfFile2 live in kernelbase.dll and are only in the OneCore umbrella
// import library; resolve them once at runtime. Function types come straight from the SDK declarations.
struct MemApi {
  decltype(&::VirtualAlloc2) virtual_alloc2 = nullptr;
  decltype(&::MapViewOfFile3) map_view_of_file3 = nullptr;
  decltype(&::UnmapViewOfFile2) unmap_view_of_file2 = nullptr;
};

template <class Fn>
Fn load(HMODULE m, const char* name) {
  return m ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}

const MemApi& mem_api() {
  static const MemApi api = [] {
    MemApi a;
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    a.virtual_alloc2 = load<decltype(a.virtual_alloc2)>(kb, "VirtualAlloc2");
    a.map_view_of_file3 = load<decltype(a.map_view_of_file3)>(kb, "MapViewOfFile3");
    a.unmap_view_of_file2 = load<decltype(a.unmap_view_of_file2)>(kb, "UnmapViewOfFile2");
    return a;
  }();
  return api;
}

const SYSTEM_INFO& sysinfo() {
  static const SYSTEM_INFO si = [] {
    SYSTEM_INFO s{};
    GetSystemInfo(&s);
    return s;
  }();
  return si;
}

constexpr uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
constexpr uint64_t round_down(uint64_t v, uint64_t a) { return v & ~(a - 1); }
bool aligned(uint64_t v, uint64_t a) { return (v & (a - 1)) == 0; }
void* ptr(uint64_t a) { return reinterpret_cast<void*>(static_cast<uintptr_t>(a)); }
// True if [addr, addr+len) lies inside [rb, rb+rsize). Overflow-safe: `addr + len` is never formed, so a huge `len`
// cannot wrap around and pass the check (it would otherwise reach VirtualAlloc/VirtualProtect unvalidated).
bool within(uint64_t rb, uint64_t rsize, uint64_t addr, uint64_t len) {
  return addr >= rb && addr - rb <= rsize && len <= rsize - (addr - rb);
}

}  // namespace

size_t page_size() { return sysinfo().dwPageSize; }
size_t allocation_granularity() { return sysinfo().dwAllocationGranularity; }
uint64_t user_address_min() { return reinterpret_cast<uint64_t>(sysinfo().lpMinimumApplicationAddress); }
uint64_t user_address_max() { return reinterpret_cast<uint64_t>(sysinfo().lpMaximumApplicationAddress); }

const char* to_string(RegionKind k) {
  switch (k) {
    case RegionKind::Private: return "private";
    case RegionKind::View: return "view";
    default: return "placeholder";
  }
}

// ---- large pages -------------------------------------------------------------------------------------------------

LargePageInfo query_large_pages() {
  LargePageInfo info;
  info.minimum = GetLargePageMinimum();
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return info;
  LUID lock_luid{};
  if (LookupPrivilegeValueW(nullptr, SE_LOCK_MEMORY_NAME, &lock_luid)) {
    DWORD len = 0;
    GetTokenInformation(tok, TokenPrivileges, nullptr, 0, &len);
    if (len >= sizeof(DWORD)) {
      std::vector<std::byte> buf(len);
      if (GetTokenInformation(tok, TokenPrivileges, buf.data(), len, &len) && len <= buf.size()) {
        DWORD count = 0;
        std::memcpy(&count, buf.data(), sizeof count);
        const size_t first = offsetof(TOKEN_PRIVILEGES, Privileges);
        // Bounds check: never trust PrivilegeCount beyond what the returned buffer holds.
        const size_t fits = len > first ? (len - first) / sizeof(LUID_AND_ATTRIBUTES) : 0;
        for (size_t i = 0; i < std::min<size_t>(count, fits); ++i) {
          LUID_AND_ATTRIBUTES la;
          std::memcpy(&la, buf.data() + first + i * sizeof la, sizeof la);
          if (la.Luid.LowPart == lock_luid.LowPart && la.Luid.HighPart == lock_luid.HighPart) {
            info.privilege_present = true;
            info.privilege_enabled = (la.Attributes & SE_PRIVILEGE_ENABLED) != 0;
          }
        }
      }
    }
  }
  CloseHandle(tok);
  return info;
}

json::Value to_json(const LargePageInfo& lp) {
  json::Value v;
  v["large_page_minimum"] = static_cast<uint64_t>(lp.minimum);
  v["lock_memory_privilege_present"] = lp.privilege_present;
  v["lock_memory_privilege_enabled"] = lp.privilege_enabled;
  v["usable"] = lp.usable();
  return v;
}

// ---- GuestAddressSpace -------------------------------------------------------------------------------------------

GuestAddressSpace::~GuestAddressSpace() { destroy(); }

GuestAddressSpace::GuestAddressSpace(GuestAddressSpace&& o) noexcept { *this = std::move(o); }

GuestAddressSpace& GuestAddressSpace::operator=(GuestAddressSpace&& o) noexcept {
  if (this != &o) {
    destroy();
    base_ = std::exchange(o.base_, 0);
    size_ = std::exchange(o.size_, 0);
    requested_base_ = std::exchange(o.requested_base_, 0);
    last_error_ = std::exchange(o.last_error_, 0);
    regions_ = std::move(o.regions_);
    o.regions_.clear();
    std::swap(mu_, o.mu_);
    if (!o.mu_) o.mu_ = std::make_unique<std::mutex>();
  }
  return *this;
}

void GuestAddressSpace::destroy() noexcept {
  const auto& api = mem_api();
  for (const auto& [b, r] : regions_) {
    BOOL ok = TRUE;
    if (r.kind == RegionKind::View)
      ok = api.unmap_view_of_file2 ? api.unmap_view_of_file2(GetCurrentProcess(), ptr(b), 0) : UnmapViewOfFile(ptr(b));
    else  // private allocation or placeholder: MEM_RELEASE with size 0 releases the whole region
      ok = VirtualFree(ptr(b), 0, MEM_RELEASE);
    if (!ok) VI_WARN("guest memory: releasing %s region 0x%llx failed: %lu", to_string(r.kind),
                     static_cast<unsigned long long>(b), GetLastError());
  }
  regions_.clear();
  base_ = size_ = 0;
}

std::expected<GuestAddressSpace, uint32_t> GuestAddressSpace::reserve(uint64_t preferred_base, uint64_t size,
                                                                      bool allow_fallback) {
  const auto& api = mem_api();
  if (!api.virtual_alloc2) return std::unexpected(static_cast<uint32_t>(ERROR_PROC_NOT_FOUND));
  const uint64_t gran = allocation_granularity();
  size = round_up(size, gran);
  if (size == 0) return std::unexpected(static_cast<uint32_t>(ERROR_INVALID_PARAMETER));
  preferred_base = round_down(preferred_base, gran);
  const ULONG type = MEM_RESERVE | MEM_RESERVE_PLACEHOLDER;  // placeholders must be PAGE_NOACCESS
  void* p = nullptr;
  DWORD err = ERROR_INVALID_ADDRESS;
  if (preferred_base) {
    p = api.virtual_alloc2(GetCurrentProcess(), ptr(preferred_base), size, type, PAGE_NOACCESS, nullptr, 0);
    if (!p) err = GetLastError();
  }
  if (!p && allow_fallback) {
    // Fallback 1: let the memory manager pick a range at or above the preferred base. HighestEndingAddress must be
    // one byte below a granularity boundary.
    MEM_ADDRESS_REQUIREMENTS req{};
    req.LowestStartingAddress = ptr(std::max(round_up(user_address_min(), gran), preferred_base));
    req.HighestEndingAddress = ptr(round_down(user_address_max() + 1, gran) - 1);
    req.Alignment = 0;
    MEM_EXTENDED_PARAMETER param{};
    param.Type = MemExtendedParameterAddressRequirements;
    param.Pointer = &req;
    p = api.virtual_alloc2(GetCurrentProcess(), nullptr, size, type, PAGE_NOACCESS, &param, 1);
    // Fallback 2: anywhere.
    if (!p) p = api.virtual_alloc2(GetCurrentProcess(), nullptr, size, type, PAGE_NOACCESS, nullptr, 0);
    if (!p) err = GetLastError();
  }
  if (!p) return std::unexpected(static_cast<uint32_t>(err));
  GuestAddressSpace g;
  g.base_ = reinterpret_cast<uint64_t>(p);
  g.size_ = size;
  g.requested_base_ = preferred_base;
  g.regions_.emplace(g.base_, Region{size, RegionKind::Placeholder});
  if (g.base_ != preferred_base)
    VI_INFO("guest memory: preferred base 0x%llx unavailable (error %lu), reserved at 0x%llx",
            static_cast<unsigned long long>(preferred_base), err, static_cast<unsigned long long>(g.base_));
  return g;
}

bool GuestAddressSpace::contains(uint64_t addr, uint64_t len) const {
  return valid() && addr >= base_ && len <= size_ && addr - base_ <= size_ - len;
}

bool GuestAddressSpace::carve_locked(uint64_t addr, uint64_t len) {
  const uint64_t gran = allocation_granularity();
  if (len == 0 || !aligned(addr, gran) || !aligned(len, gran) || !contains(addr, len)) {
    fail(ERROR_INVALID_PARAMETER);
    return false;
  }
  // Collect the regions overlapping [addr, addr+len); all must be placeholders.
  auto first = std::prev(regions_.upper_bound(addr));
  auto last = first;
  for (auto it = first; it != regions_.end() && it->first < addr + len; ++it) {
    if (it->second.kind != RegionKind::Placeholder) {
      fail(ERROR_INVALID_ADDRESS);
      return false;
    }
    last = it;
  }
  // Merge several adjacent placeholders into one first (range must exactly span them).
  if (first != last) {
    const uint64_t s = first->first;
    const uint64_t e = last->first + last->second.size;
    if (!VirtualFree(ptr(s), e - s, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)) {
      fail(GetLastError());
      return false;
    }
    regions_.erase(std::next(first), std::next(last));
    first->second.size = e - s;
  }
  const uint64_t rb = first->first;
  const uint64_t re = rb + first->second.size;
  // Splitting: VirtualFree(start, n, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) cuts the first n bytes of a
  // placeholder off into their own placeholder.
  if (addr > rb) {
    if (!VirtualFree(ptr(rb), addr - rb, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
      fail(GetLastError());
      return false;
    }
    first->second.size = addr - rb;
    regions_.emplace(addr, Region{re - addr, RegionKind::Placeholder});
  }
  if (addr + len < re) {
    if (!VirtualFree(ptr(addr), len, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
      fail(GetLastError());
      return false;
    }
    regions_[addr] = Region{len, RegionKind::Placeholder};
    regions_.emplace(addr + len, Region{re - (addr + len), RegionKind::Placeholder});
  }
  return true;
}

void GuestAddressSpace::coalesce_locked(uint64_t addr) {
  auto it = regions_.find(addr);
  if (it == regions_.end() || it->second.kind != RegionKind::Placeholder) return;
  auto first = it;
  while (first != regions_.begin() && std::prev(first)->second.kind == RegionKind::Placeholder) --first;
  auto last = it;
  while (std::next(last) != regions_.end() && std::next(last)->second.kind == RegionKind::Placeholder) ++last;
  if (first == last) return;
  const uint64_t s = first->first;
  const uint64_t e = last->first + last->second.size;
  if (!VirtualFree(ptr(s), e - s, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)) {
    VI_WARN("guest memory: coalescing placeholders [0x%llx, 0x%llx) failed: %lu", static_cast<unsigned long long>(s),
            static_cast<unsigned long long>(e), GetLastError());
    return;  // still consistent: the placeholders simply stay separate
  }
  regions_.erase(std::next(first), std::next(last));
  first->second.size = e - s;
}

bool GuestAddressSpace::split(uint64_t addr, uint64_t len) {
  std::lock_guard lock(*mu_);
  return carve_locked(addr, len);
}

void* GuestAddressSpace::allocate(uint64_t addr, uint64_t len, uint32_t protect, bool commit) {
  std::lock_guard lock(*mu_);
  const auto& api = mem_api();
  if (!carve_locked(addr, len)) return nullptr;
  // Replace the placeholder with a private reservation at exactly `addr`, then commit separately so a failed commit
  // can be rolled back to a placeholder.
  void* p = api.virtual_alloc2(GetCurrentProcess(), ptr(addr), len, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER,
                               commit ? protect : PAGE_NOACCESS, nullptr, 0);
  if (!p) {
    fail(GetLastError());
    return nullptr;
  }
  if (commit && !VirtualAlloc(p, len, MEM_COMMIT, protect)) {
    fail(GetLastError());
    VirtualFree(p, len, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
    return nullptr;
  }
  regions_[addr] = Region{len, RegionKind::Private};
  return p;
}

void* GuestAddressSpace::map_view(void* section, uint64_t offset, uint64_t addr, uint64_t len, uint32_t protect) {
  std::lock_guard lock(*mu_);
  const auto& api = mem_api();
  // UnmapViewOfFile2 is required too: release() of a View region calls it unconditionally.
  if (!api.map_view_of_file3 || !api.unmap_view_of_file2 || !section || !aligned(offset, allocation_granularity())) {
    fail(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  if (!carve_locked(addr, len)) return nullptr;
  void* p = api.map_view_of_file3(static_cast<HANDLE>(section), GetCurrentProcess(), ptr(addr), offset, len,
                                  MEM_REPLACE_PLACEHOLDER, protect, nullptr, 0);
  if (!p) {
    fail(GetLastError());
    return nullptr;
  }
  regions_[addr] = Region{len, RegionKind::View};
  return p;
}

bool GuestAddressSpace::commit(uint64_t addr, uint64_t len, uint32_t protect) {
  std::lock_guard lock(*mu_);
  auto it = regions_.upper_bound(addr);
  if (len == 0 || it == regions_.begin()) return fail(ERROR_INVALID_PARAMETER), false;
  --it;
  if (it->second.kind != RegionKind::Private || !within(it->first, it->second.size, addr, len))
    return fail(ERROR_INVALID_ADDRESS), false;
  if (!VirtualAlloc(ptr(addr), len, MEM_COMMIT, protect)) return fail(GetLastError()), false;
  return true;
}

bool GuestAddressSpace::decommit(uint64_t addr, uint64_t len) {
  std::lock_guard lock(*mu_);
  auto it = regions_.upper_bound(addr);
  if (len == 0 || it == regions_.begin()) return fail(ERROR_INVALID_PARAMETER), false;
  --it;
  if (it->second.kind != RegionKind::Private || !within(it->first, it->second.size, addr, len))
    return fail(ERROR_INVALID_ADDRESS), false;
  if (!VirtualFree(ptr(addr), len, MEM_DECOMMIT)) return fail(GetLastError()), false;
  return true;
}

bool GuestAddressSpace::protect(uint64_t addr, uint64_t len, uint32_t prot, uint32_t* old_protect) {
  std::lock_guard lock(*mu_);
  auto it = regions_.upper_bound(addr);
  if (len == 0 || it == regions_.begin()) return fail(ERROR_INVALID_PARAMETER), false;
  --it;
  if (it->second.kind == RegionKind::Placeholder || !within(it->first, it->second.size, addr, len))
    return fail(ERROR_INVALID_ADDRESS), false;
  DWORD old = 0;
  if (!VirtualProtect(ptr(addr), len, prot, &old)) return fail(GetLastError()), false;
  if (old_protect) *old_protect = old;
  return true;
}

bool GuestAddressSpace::release(uint64_t addr) {
  std::lock_guard lock(*mu_);
  auto it = regions_.find(addr);
  if (it == regions_.end() || it->second.kind == RegionKind::Placeholder) return fail(ERROR_INVALID_ADDRESS), false;
  const auto& api = mem_api();
  BOOL ok;
  if (it->second.kind == RegionKind::View)
    ok = api.unmap_view_of_file2(GetCurrentProcess(), ptr(addr), MEM_PRESERVE_PLACEHOLDER);
  else
    ok = VirtualFree(ptr(addr), it->second.size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
  if (!ok) return fail(GetLastError()), false;
  it->second.kind = RegionKind::Placeholder;
  coalesce_locked(addr);
  return true;
}

std::vector<RegionInfo> GuestAddressSpace::regions() const {
  std::lock_guard lock(*mu_);
  std::vector<RegionInfo> out;
  out.reserve(regions_.size());
  for (const auto& [b, r] : regions_) out.push_back({b, r.size, r.kind});
  return out;
}

// ---- code caves --------------------------------------------------------------------------------------------------

bool rel32_reachable(uint64_t next_ip, uint64_t to, uint64_t len) {
  if (len == 0) len = 1;
  auto ok = [next_ip](uint64_t a) {
    const int64_t d = static_cast<int64_t>(a - next_ip);
    return d >= std::numeric_limits<int32_t>::min() && d <= std::numeric_limits<int32_t>::max();
  };
  return ok(to) && ok(to + len - 1);
}

std::optional<uint64_t> find_free_near(uint64_t target, uint64_t size) {
  const uint64_t gran = allocation_granularity();
  const uint64_t need = round_up(std::max<uint64_t>(size, 1), gran);
  // Keep one granule of margin so the instruction that references the cave (somewhere near `target`) also reaches.
  const uint64_t reach = (uint64_t{1} << 31) - gran;
  const uint64_t lo = std::max(round_up(user_address_min(), gran), target > reach ? target - reach : 0);
  const uint64_t hi = std::min(user_address_max() + 1, target + reach);  // exclusive end for the block
  std::optional<uint64_t> best;
  uint64_t best_dist = UINT64_MAX;
  auto consider = [&](uint64_t c) {
    if (c < lo || c + need > hi) return;
    const uint64_t dist = c > target ? c - target : (c + need <= target ? target - (c + need) : 0);
    if (dist < best_dist && rel32_reachable(target, c, need)) {
      best_dist = dist;
      best = c;
    }
  };
  MEMORY_BASIC_INFORMATION mbi{};
  for (uint64_t a = lo; a < hi;) {
    if (VirtualQuery(ptr(a), &mbi, sizeof mbi) != sizeof mbi) break;
    const uint64_t rb = reinterpret_cast<uint64_t>(mbi.BaseAddress);
    const uint64_t re = rb + mbi.RegionSize;
    if (re <= a) break;  // defensive: no forward progress
    if (mbi.State == MEM_FREE) {
      const uint64_t s = round_up(std::max(rb, lo), gran);
      const uint64_t e = std::min(re, hi);
      if (s < e && e - s >= need) {
        consider(s);                                  // lowest fit
        consider(round_down(e - need, gran));         // highest fit
        if (target >= s && target < e) consider(std::clamp(round_down(target, gran), s, round_down(e - need, gran)));
      }
    }
    a = re;
  }
  return best;
}

CodeCave::~CodeCave() {
  if (base_) VirtualFree(base_, 0, MEM_RELEASE);
}

CodeCave::CodeCave(CodeCave&& o) noexcept : base_(std::exchange(o.base_, nullptr)), size_(std::exchange(o.size_, 0)) {}

CodeCave& CodeCave::operator=(CodeCave&& o) noexcept {
  if (this != &o) {
    if (base_) VirtualFree(base_, 0, MEM_RELEASE);
    base_ = std::exchange(o.base_, nullptr);
    size_ = std::exchange(o.size_, 0);
  }
  return *this;
}

bool CodeCave::set_protection(uint32_t protect) {
  if (!base_) return false;
  DWORD old = 0;
  if (!VirtualProtect(base_, size_, protect, &old)) return false;
  FlushInstructionCache(GetCurrentProcess(), base_, size_);
  return true;
}

std::optional<CodeCave> allocate_code_cave(uint64_t target, size_t size, uint32_t protect) {
  const uint64_t need = round_up(std::max<uint64_t>(size, 1), allocation_granularity());
  for (int attempt = 0; attempt < 16; ++attempt) {
    const auto c = find_free_near(target, need);
    if (!c) return std::nullopt;
    void* p = VirtualAlloc(ptr(*c), need, MEM_RESERVE | MEM_COMMIT, protect);
    if (p == ptr(*c)) {
      CodeCave cave;
      cave.base_ = p;
      cave.size_ = static_cast<size_t>(need);
      return cave;
    }
    if (p) VirtualFree(p, 0, MEM_RELEASE);
    // Another thread grabbed the range between VirtualQuery and VirtualAlloc: scan again.
  }
  return std::nullopt;
}

}  // namespace vi::runtime
