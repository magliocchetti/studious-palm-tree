#pragma once
// B1 ISA bridge: loads an x64 PE32+ guest DLL into a GuestAddressSpace and runs it natively on this host, with the
// compatibility patches of vi/recomp/patcher.h applied (AMD-only instructions, CPUID virtualization, TSC rebasing).
//
//   HleRegistry hle;  hle.add("vi_hle_test.dll", "hle_add", &my_hle_add);
//   LoadOptions opt;  opt.hle = &hle;  opt.host_exports = {{"kernel32.dll", "QueryPerformanceCounter"}};
//   auto m = GuestModule::load("guest.dll", opt);
//   auto fn = m->export_fn<uint64_t (*)(uint64_t)>("g_extrq_imm");
//
// Phase 1 scope: PE32+ x64 (Win64 ABI, no red zone, .pdata present). Refused: other machines/formats, images with a
// TLS directory ("tls-unsupported"), delay-load imports, sections both writable and executable (W^X), and
// relocation-stripped images whose preferred base is taken.
//
// Address layout (one reservation, so every trampoline is within rel32 reach of the image):
//   [base, base + align64K(SizeOfImage))  the image: headers R, sections by characteristics (X: RX, W: RW, else R)
//   cave (kCaveBytes):  import stubs (RX) | patch region: trampolines (RX) + PatchData (RW, own page) |
//                       function table + unwind info (R)
// No page is ever writable and executable at once: everything is written while RW, then flipped.
//
// Unwinding: ONE growable function table (RtlAddGrowableFunctionTable, winnt.h:23867) with RangeBase = image base
// covers the image's .pdata (copied) and the trampolines. Each trampoline is split into ranges of constant stack
// depth d (RSP = guest RSP - d, unwind.h). d == 0 ranges are indirect entries (RUNTIME_FUNCTION_INDIRECT,
// winnt.h:4544) that resolve to the guest function's own entry, so unwinding there IS the guest function's unwind;
// d > 0 ranges carry UNWIND_INFO = UWOP_ALLOC(d) followed by the guest function's codes, all at prolog offset 0.
// Indirect RVAs are relative to the table's base, which is why image and trampolines share one table.
//
// Exceptions inside trampolines (see eh_guard.h, fault_fixup.h): a trampoline frame never runs the guest function's
// language handler, so spans inside a guarded __try scope are only kept when nothing in them can fault; spans in
// functions with any other handler (C++ EH, GS) are refused. When an RCP/RSQRT memory operand faults while the
// replacement runs under kTempMxcsr, a vectored handler restores the guest MXCSR before the frames unwind.
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"
#include "vi/recomp/image.h"
#include "vi/recomp/patcher.h"
#include "vi/recomp/result.h"
#include "vi/runtime/guest_memory.h"

namespace vi::isa_bridge {

using recomp::Error;
using recomp::Result;

// Raised (non-continuable) by the stub of an import nothing resolved. Bit 29 marks an application-defined code
// (Microsoft Learn, RaiseException: "Bit 29 is reserved for application-defined codes"). ExceptionInformation[0] =
// const char* DLL name, [1] = const char* symbol ("#<ordinal>" for ordinal imports); both live until unload.
inline constexpr uint32_t kUnresolvedImportException = 0xE0564942;

// Reserved beyond SizeOfImage: import stubs, trampolines, PatchData and unwind data.
inline constexpr uint64_t kCaveBytes = (8ull << 20) + (64ull << 10);

// High-level emulation functions the guest imports by (DLL, name). DLL names compare case-insensitively.
class HleRegistry {
 public:
  void add(std::string_view dll, std::string_view name, const void* fn);
  const void* find(std::string_view dll, std::string_view name) const;

 private:
  std::map<std::string, const void*, std::less<>> fns_;  // "<lowercase dll>!<name>"
};

struct HostExport {
  std::string dll;   // must already be loaded in this process (GetModuleHandleW; nothing is ever LoadLibrary'd)
  std::string name;
};

enum class PatchMode : uint8_t {
  Patch,    // plan_patches + emit_patches (the bridge)
  VehOnly,  // unpatched image; every EXTRQ/INSERTQ (both forms) is emulated by sse4a::VehBridge
  None,     // unpatched image, nothing emulated (native reference: Intel RCP/RSQRT, host CPUID/TSC)
};

struct LoadOptions {
  bool require_preferred_base = false;
  recomp::PatchPolicy policy;
  PatchMode mode = PatchMode::Patch;
  const HleRegistry* hle = nullptr;  // must outlive the load call only (resolved addresses are copied)
  std::vector<HostExport> host_exports;
};

enum class ImportBinding : uint8_t { Hle, Host, Stub };
std::string_view to_string(ImportBinding b);  // "hle" | "host" | "stub"

struct ResolvedImport {
  std::string dll, name;  // name "#<ordinal>" for ordinal imports
  uint64_t slot = 0;      // IAT slot address
  uint64_t target = 0;
  ImportBinding binding = ImportBinding::Stub;
};

// A trampoline address range of constant stack depth: for ControlPc in [begin, end) RSP = guest RSP - depth.
struct UnwindRange {
  uint64_t begin = 0, end = 0;
  uint32_t depth = 0;
  uint64_t guest_entry = 0;  // RUNTIME_FUNCTION.BeginAddress VA of the containing guest entry (0: leaf, no entry)
  bool registered = false;   // has a function-table entry (false only for depth 0 inside leaf functions)
};

// Window of an RCP/RSQRT replacement during which MXCSR = kTempMxcsr; the guest value is at [RSP + rsp_offset].
struct MxcsrWindow {
  uint64_t begin = 0, end = 0;
  uint32_t rsp_offset = 0;
};

struct CpuidReport {
  bool host_hypervisor_bit = false;  // CPUID.1:ECX[31] on this host
  bool hypervisor_hidden = false;    // the default profile cleared it (and has no 0x4000_0000+ leaves)
};

// Accessors stay valid after unload() (they describe what was loaded); base()/patch_data() then report 0/nullptr.
class GuestModule {
 public:
  ~GuestModule();
  GuestModule(GuestModule&&) noexcept;
  GuestModule& operator=(GuestModule&&) noexcept;
  GuestModule(const GuestModule&) = delete;
  GuestModule& operator=(const GuestModule&) = delete;

  static Result<GuestModule> load(const std::string& path, const LoadOptions& opt);
  // Reverses everything load() did (function table, VEH registrations, memory reservation). Idempotent.
  void unload();
  bool loaded() const;

  uint64_t base() const;
  uint64_t preferred_base() const;
  bool at_preferred_base() const;
  bool relocated() const;  // DIR64 relocations were applied
  uint64_t reservation_size() const;
  std::vector<runtime::RegionInfo> regions() const;

  // The image as mapped (addresses at base()).
  const recomp::Image& image() const;
  std::optional<uint64_t> export_address(std::string_view name) const;
  template <class Fn>
  Fn export_fn(std::string_view name) const {
    auto a = export_address(name);
    return a ? reinterpret_cast<Fn>(static_cast<uintptr_t>(*a)) : nullptr;
  }

  PatchMode mode() const;
  const recomp::PatchPlan& plan() const;          // empty unless mode() == Patch
  const recomp::EmittedPatches& patches() const;  // empty unless mode() == Patch
  // PatchData in the cave (RW page); nullptr unless mode() == Patch.
  recomp::PatchData* patch_data() const;
  const std::vector<ResolvedImport>& imports() const;
  const std::vector<UnwindRange>& unwind_ranges() const;
  const std::vector<MxcsrWindow>& mxcsr_windows() const;
  const std::vector<uint64_t>& veh_sites() const;
  uint32_t function_table_entries() const;
  CpuidReport cpuid_report() const;
  json::Value report() const;

 private:
  GuestModule();
  struct State;
  std::unique_ptr<State> s_;
};

}  // namespace vi::isa_bridge
