#pragma once
// Guest address-space manager built on Windows placeholders (VirtualAlloc2 + MEM_RESERVE_PLACEHOLDER).
//
// A GuestAddressSpace owns one contiguous VA range. Internally it is a sorted map of non-overlapping regions, each
// either a Placeholder (reserved, no backing, can be split/coalesced), Private memory (VirtualAlloc2 with
// MEM_REPLACE_PLACEHOLDER) or a mapped section View (MapViewOfFile3 with MEM_REPLACE_PLACEHOLDER), which lets a
// recompiled guest see memory at the exact virtual addresses it expects:
//   reserve()   -> one placeholder at the preferred base (fallback: anywhere above it, then anywhere)
//   split()     -> VirtualFree(MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) carves a sub-range into its own placeholder
//   allocate()  -> placeholder -> private (reserved or committed) memory at a FIXED address
//   map_view()  -> placeholder -> file/section view at a FIXED address (aliasing / shared memory)
//   commit()/decommit()/protect() -> page-granular (4 KiB) operations inside a private region
//   release()   -> private/view region -> placeholder again (VirtualFree / UnmapViewOfFile2 with
//                  MEM_PRESERVE_PLACEHOLDER), then adjacent placeholders are coalesced (MEM_COALESCE_PLACEHOLDERS)
// Placeholder boundaries live on the 64 KiB allocation granularity; addresses/sizes passed to split/allocate/
// map_view/release must be 64 KiB aligned. All methods are thread-safe (internal mutex).
//
// Protection values are Win32 PAGE_* constants (uint32_t so this header does not need <windows.h>).
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "vi/core/json.h"

namespace vi::runtime {

// Suggested fixed guest base: 16 TiB, inside the 128 TiB x64 user range and far from where Windows places images
// (0x7FF...), heaps and the CFG bitmap.
inline constexpr uint64_t kDefaultGuestBase = 0x0000'1000'0000'0000ull;

size_t page_size();               // 4 KiB
size_t allocation_granularity();  // 64 KiB
uint64_t user_address_min();
uint64_t user_address_max();      // inclusive (lpMaximumApplicationAddress)

struct LargePageInfo {
  size_t minimum = 0;               // GetLargePageMinimum() (0: not supported)
  bool privilege_present = false;   // SeLockMemoryPrivilege is in the process token
  bool privilege_enabled = false;   // ...and currently enabled (we never try to enable it)
  bool usable() const { return minimum != 0 && privilege_enabled; }
};
LargePageInfo query_large_pages();
json::Value to_json(const LargePageInfo& lp);

enum class RegionKind : uint8_t { Placeholder, Private, View };
const char* to_string(RegionKind k);

struct RegionInfo {
  uint64_t base = 0;
  uint64_t size = 0;
  RegionKind kind = RegionKind::Placeholder;
};

class GuestAddressSpace {
 public:
  GuestAddressSpace() = default;
  ~GuestAddressSpace();
  GuestAddressSpace(GuestAddressSpace&& o) noexcept;
  GuestAddressSpace& operator=(GuestAddressSpace&& o) noexcept;
  GuestAddressSpace(const GuestAddressSpace&) = delete;
  GuestAddressSpace& operator=(const GuestAddressSpace&) = delete;

  // Reserves `size` bytes (rounded up to 64 KiB) as a single placeholder at `preferred_base` (rounded down to
  // 64 KiB). If that range is unavailable and allow_fallback is set, tries [preferred_base, user max] via
  // MEM_ADDRESS_REQUIREMENTS, then anywhere. Error = Win32 error code.
  static std::expected<GuestAddressSpace, uint32_t> reserve(uint64_t preferred_base, uint64_t size,
                                                            bool allow_fallback = true);

  bool valid() const { return size_ != 0; }
  uint64_t base() const { return base_; }
  uint64_t size() const { return size_; }
  uint64_t requested_base() const { return requested_base_; }
  bool at_requested_base() const { return valid() && base_ == requested_base_; }
  bool contains(uint64_t addr, uint64_t len) const;

  // Ensures [addr, addr+len) is exactly one placeholder region (it must currently lie inside placeholders only).
  bool split(uint64_t addr, uint64_t len);
  // Replaces the placeholder range with private memory; commit=false leaves it MEM_RESERVE (commit pages later).
  void* allocate(uint64_t addr, uint64_t len, uint32_t protect, bool commit = true);
  // Maps `len` bytes of `section` (a file-mapping HANDLE) at `offset` to exactly `addr`.
  void* map_view(void* section, uint64_t offset, uint64_t addr, uint64_t len, uint32_t protect);
  // Page-granular operations inside a Private region.
  bool commit(uint64_t addr, uint64_t len, uint32_t protect);
  bool decommit(uint64_t addr, uint64_t len);
  bool protect(uint64_t addr, uint64_t len, uint32_t protect, uint32_t* old_protect = nullptr);
  // Turns the Private/View region starting at `addr` back into a placeholder (and coalesces neighbours).
  bool release(uint64_t addr);

  std::vector<RegionInfo> regions() const;
  uint32_t last_error() const { return last_error_; }

 private:
  struct Region {
    uint64_t size;
    RegionKind kind;
  };
  using Map = std::map<uint64_t, Region>;
  bool carve_locked(uint64_t addr, uint64_t len);
  void coalesce_locked(uint64_t addr);
  void fail(uint32_t err) { last_error_ = err; }
  void destroy() noexcept;

  uint64_t base_ = 0;
  uint64_t size_ = 0;
  uint64_t requested_base_ = 0;
  uint32_t last_error_ = 0;
  Map regions_;
  std::unique_ptr<std::mutex> mu_ = std::make_unique<std::mutex>();
};

// ---- code caves (rel32 trampolines) ------------------------------------------------------------------------------
// A rel32 branch/RIP-relative operand reaches next_ip + [-2^31, 2^31-1]. rel32_reachable() checks that every byte of
// [to, to+len) is reachable from an instruction ending at next_ip.
bool rel32_reachable(uint64_t next_ip, uint64_t to, uint64_t len = 1);

// Scans the address space with VirtualQuery for a MEM_FREE range of `size` bytes, 64 KiB aligned, such that the
// whole block is within +/- 2 GiB (minus a safety margin) of `target`. Returns the candidate closest to target.
std::optional<uint64_t> find_free_near(uint64_t target, uint64_t size);

// Executable block allocated inside rel32 reach of a target address. Freed on destruction.
class CodeCave {
 public:
  CodeCave() = default;
  ~CodeCave();
  CodeCave(CodeCave&& o) noexcept;
  CodeCave& operator=(CodeCave&& o) noexcept;
  CodeCave(const CodeCave&) = delete;
  CodeCave& operator=(const CodeCave&) = delete;
  void* data() const { return base_; }
  uint64_t address() const { return reinterpret_cast<uint64_t>(base_); }
  size_t size() const { return size_; }
  // Changes protection of the whole cave (e.g. RW while writing, then PAGE_EXECUTE_READ) and flushes the I-cache.
  bool set_protection(uint32_t protect);

 private:
  friend std::optional<CodeCave> allocate_code_cave(uint64_t, size_t, uint32_t);
  void* base_ = nullptr;
  size_t size_ = 0;
};

// Finds free space near `target` (find_free_near) and commits it with `protect` (default PAGE_READWRITE: write the
// trampoline, then set_protection(PAGE_EXECUTE_READ) - W^X). Retries if another thread races for the same range.
std::optional<CodeCave> allocate_code_cave(uint64_t target, size_t size, uint32_t protect = 0x04 /*PAGE_READWRITE*/);

}  // namespace vi::runtime
