#pragma once
// Exception-handling data of a PE32+ guest (.pdata / .xdata) and the trampoline rules that depend on it.
//
// Why: a trampoline is a frame of its own. The dispatcher looks up RUNTIME_FUNCTIONs by RIP, so an exception raised
// by an instruction inside a trampoline never reaches the guest function's language handler, and SEH __except /
// C++ catch continuation targets (only the handler data names them; the CFG does not know them) must never land
// inside the bytes a span overwrites. Microsoft Learn, "x64 exception handling": RUNTIME_FUNCTION / UNWIND_INFO /
// UNWIND_CODE layout, chained unwind info, language-specific handler data; scope table layout:
// SCOPE_TABLE_AMD64 (winnt.h:2918).
//
// Rules applied to every Trampoline site (apply_eh_guard); a violating EXTRQ/INSERTQ site falls back to the VEH,
// anything else is Refused with the reason:
//   1. no SEH continuation target (__except JumpTarget) and no filter/termination funclet entry lies strictly inside
//      the span (the span start itself is fine: execution resuming there takes the jmp into the trampoline);
//   2. the span lies in one function-table entry, after that entry's prolog, and the entry's unwind info is one this
//      bridge can re-emit (version 1, documented operation codes, no indirect entry);
//   3. the function has no language handler, or __C_specific_handler; any other handler (C++ EH, GS checks, ...)
//      refuses every span in it, because its guarded ranges and continuation targets are not parsed;
//   4. a span overlapping a __try scope is kept only if nothing in the trampoline can raise an exception (the
//      replacement and every relocated instruction; see span_cannot_fault).
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "vi/recomp/image.h"
#include "vi/recomp/patcher.h"
#include "vi/recomp/result.h"

namespace vi::isa_bridge {

enum class HandlerKind : uint8_t { None, CSpecific, Other };

// One SCOPE_TABLE_AMD64 record, as virtual addresses. handler: filter (__except) or termination (__finally) funclet,
// or the constant 1 (EXCEPTION_EXECUTE_HANDLER) for a constant filter. jump_target: __except block, 0 for __finally.
struct ScopeRecord {
  uint64_t begin = 0, end = 0, handler = 0, jump_target = 0;
};

// A .pdata entry with its unwind info resolved (chains followed for the handler and the codes).
struct UnwindEntry {
  uint64_t begin = 0, end = 0;  // VAs
  uint64_t record = 0;          // VA of this RUNTIME_FUNCTION record in .pdata
  uint64_t primary_begin = 0;   // VA of the primary entry (== begin unless chained)
  uint8_t version = 0, prolog_size = 0, frame_register = 0, frame_offset = 0;
  HandlerKind handler = HandlerKind::None;  // of the primary entry
  uint64_t handler_address = 0;
  std::string handler_name;                 // import / symbol name when known
  std::vector<ScopeRecord> scopes;          // CSpecific only
  std::vector<uint16_t> codes;              // UNWIND_CODE slots: this entry's, then each chain parent's
  std::string unsupported;                  // non-empty: why no trampoline unwind data can be derived from it
};

class EhIndex {
 public:
  static recomp::Result<EhIndex> build(const recomp::Image& img);

  const UnwindEntry* entry_for(uint64_t va) const;
  const std::vector<UnwindEntry>& entries() const { return entries_; }
  // Every scope-table JumpTarget and filter/termination funclet address (rule 1).
  const std::set<uint64_t>& eh_targets() const { return targets_; }
  // Continuation targets known from elsewhere (e.g. C++ EH metadata parsed by a caller).
  void add_eh_target(uint64_t va) { targets_.insert(va); }

 private:
  std::vector<UnwindEntry> entries_;  // sorted by begin
  std::set<uint64_t> targets_;
};

// True if no instruction of the site's trampoline can raise an exception: the replacement is RDTSC/RDTSCP/CPUID/
// EXTRQ/INSERTQ or an RCP/RSQRT register form (it divides under kTempMxcsr, all exceptions masked), and every
// relocated neighbour is an integer/register instruction without a memory access (no DIV/IDIV, no x87/SSE math,
// which can trap when the guest unmasks exceptions).
bool span_cannot_fault(const recomp::Image& img, const recomp::PatchSite& site);

// Applies rules 1-4 to every Trampoline site. Returns the number of sites changed.
size_t apply_eh_guard(recomp::PatchPlan& plan, const recomp::Image& img, const EhIndex& eh,
                      const recomp::PatchPolicy& policy);

}  // namespace vi::isa_bridge
