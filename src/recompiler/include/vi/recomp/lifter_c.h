#pragma once
// x86-64 -> C++ lifter for recovered functions (integer subset).
//
// Output: one C++ translation unit (includes vi/recomp/lifted_rt.h) with one `void f_<va>(GuestCpu&)`
// per lifted function: per-block labels + goto, direct calls lowered to calls of other lifted functions
// with a faithful return-address push (rsp -= 8; [rsp] = return VA), `ret` lowered to rsp += 8 (+imm)
// after a runtime check that it pops exactly the slot the caller pushed (GuestFault otherwise),
// direct jumps to other function entries lowered to tail calls, resolved jump tables lowered to a
// `switch` over the computed target, memory accesses through host pointers (shared address space;
// RIP-relative addresses are rebased with vi_lifted_set_runtime_base()).
//
// Anything outside the supported subset (SSE/AVX/x87 registers, FS/GS segments, LOCK/atomics, indirect
// calls, unresolved indirect jumps, syscalls, far / 66h-prefixed returns, decode errors, instructions whose
// bytes are patched by a load-time relocation (absolute addresses are not rebased), ...) rejects the function
// with a diagnostic, and the rejection propagates to every caller. Nothing is ever lifted approximately.
// Names taken from the image (untrusted) are sanitized before they are written into generated comments.
#include <cstdint>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/image.h"
#include "vi/recomp/result.h"

namespace vi::recomp {

struct LiftRoot {
  std::string name;
  uint64_t addr = 0;
};

struct LiftedFunctionReport {
  std::string name;
  uint64_t entry = 0;
  bool root = false;
  bool lifted = false;
  std::string diagnostic;
  std::vector<uint64_t> callees;  // direct call + tail-call targets
  size_t blocks = 0;
  size_t insns = 0;
  size_t jump_tables = 0;
};

struct LiftResult {
  std::string source;
  std::vector<LiftedFunctionReport> functions;  // roots first, then transitive callees
};

struct LiftOptions {
  std::string source_label;  // e.g. input file name, written into the header comment
  bool comments = true;      // per-instruction disassembly comments
};

Result<LiftResult> lift_functions(const Image& img, const Program& prog, const std::vector<LiftRoot>& roots,
                                  const LiftOptions& opt = {});
json::Value lift_report_to_json(const LiftResult& r);

}  // namespace vi::recomp
