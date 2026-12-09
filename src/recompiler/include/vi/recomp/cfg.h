#pragma once
// Control-flow graph recovery by recursive descent.
//
// Roots: entry point, exports, function symbols, .pdata RUNTIME_FUNCTION starts, init/fini arrays,
// TLS callbacks, Guard-CF table entries, plus (transitively) direct call targets. Each function is
// explored independently; a direct `jmp` to another known function start is recorded as a tail call.
// Indirect `jmp reg` sites are matched against the MSVC/Clang x64 jump-table idiom
//     cmp idx, N ; ja/jae default        (or jbe/jb to the dispatch block)
//     [mov/movsxd idx64, idx32]
//     lea base, [rip+X]
//     mov e32, [base+idx*4+disp] | movsxd r64, [base+idx*4+disp]
//     add r64, base
//     jmp r64
// (MSVC uses base=__ImageBase and disp=table RVA; Clang uses base=table and disp=0) and the absolute
// form `jmp [idx*8+table]`. Every resolved entry must land in an executable section, otherwise the
// site stays "unresolved". Unresolved indirect jumps/calls are reported, never guessed.
#include <cstdint>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/recomp/decoder.h"
#include "vi/recomp/image.h"

namespace vi::recomp {

enum class EdgeKind : uint8_t { Fallthrough, Jump, CondTaken, CondFallthrough, JumpTable };
std::string_view to_string(EdgeKind k);

enum class Terminator : uint8_t {
  Fallthrough,   // block ends because the next instruction is a branch target
  Jmp,
  Jcc,
  Ret,
  JumpTable,     // resolved indirect jump
  IndirectJmp,   // unresolved indirect jump
  ImportJmp,     // jmp [IAT slot] (import thunk)
  TailCall,      // direct jmp to another function's entry
  Halt,          // hlt / ud2
  Trap,          // int3 / int 0x29 (__fastfail)
  DecodeError,   // flow continued into undecodable / non-executable bytes
};
std::string_view to_string(Terminator t);

struct Edge {
  uint64_t from = 0;  // block start
  uint64_t to = 0;    // block start
  EdgeKind kind = EdgeKind::Fallthrough;
};

struct BasicBlock {
  uint64_t start = 0;
  uint64_t end = 0;  // exclusive
  std::vector<Insn> insns;
  std::vector<uint64_t> succs;
  Terminator term = Terminator::Fallthrough;
};

struct JumpTable {
  uint64_t jump_addr = 0;   // the `jmp` instruction
  uint64_t table_addr = 0;  // address of entry 0
  uint64_t base = 0;        // value added to each (relative) entry; 0 for absolute tables
  uint32_t entry_count = 0;
  uint32_t entry_size = 4;  // 4 (relative) or 8 (absolute)
  bool signed_entries = true;
  uint64_t bound_check_addr = 0;  // the `cmp` establishing the index bound
  // MSVC sparse switches: `movzx idx, byte [base+i+index_table]` selects the dword entry.
  uint64_t index_table_addr = 0;  // 0 if single-level
  uint32_t index_entries = 0;     // bytes in the index table (= bound on the original index)
  bool constant_target = false;   // `lea r, [rip+X]; jmp r` (single computed target, no table)
  std::vector<uint64_t> targets;  // one per (dword) entry
};

struct CallSite {
  uint64_t addr = 0;
  uint64_t target = 0;  // direct target, or IAT slot for import calls
  bool direct = false;
  bool import = false;
  std::string import_name;
};

struct Function {
  uint64_t entry = 0;
  std::string name;
  std::vector<HintSource> sources;
  std::vector<BasicBlock> blocks;  // sorted by start
  std::vector<Edge> edges;
  std::vector<CallSite> calls;
  std::vector<std::pair<uint64_t, uint64_t>> tail_calls;  // (jmp addr, target)
  std::vector<JumpTable> jump_tables;
  std::vector<uint64_t> unresolved_jumps;  // addresses of unresolved indirect jmps
  std::vector<uint64_t> unresolved_calls;  // addresses of unresolved indirect calls
  std::vector<std::string> errors;         // decode errors, overlapping instructions, limits
  std::vector<std::string> notes;          // why an indirect jump stayed unresolved, etc.
  size_t insn_count = 0;

  const BasicBlock* block_at(uint64_t start) const;
  const JumpTable* jump_table_at(uint64_t jmp_addr) const;
};

struct CfgStats {
  uint64_t functions = 0;
  uint64_t blocks = 0;
  uint64_t instructions = 0;
  uint64_t edges = 0;
  uint64_t direct_calls = 0;
  uint64_t import_calls = 0;
  uint64_t unresolved_indirect_calls = 0;
  uint64_t unresolved_indirect_jumps = 0;
  uint64_t import_jumps = 0;
  uint64_t jump_tables = 0;
  uint64_t jump_table_entries = 0;
  uint64_t tail_calls = 0;
  uint64_t functions_with_errors = 0;
  uint64_t roots = 0;
};

struct CfgOptions {
  bool use_entry = true;
  bool use_exports = true;
  bool use_symbols = true;
  bool use_pdata = true;
  bool use_other_hints = true;  // init/fini arrays, TLS callbacks, Guard CF table
  bool follow_calls = true;     // direct call targets become functions
  std::vector<uint64_t> extra_roots;
  bool only_extra_roots = false;  // explore only extra_roots (+ callees); hints still mark known starts
  size_t max_functions = 500000;
  size_t max_insns_per_function = 250000;
  uint32_t max_jump_table_entries = 4096;
};

struct Program {
  std::vector<Function> functions;  // sorted by entry
  CfgStats stats;
  const Function* function_at(uint64_t entry) const;
};

Program recover_cfg(const Image& img, const CfgOptions& opt = {});

json::Value cfg_to_json(const Program& p, const Image& img, bool include_insns = false);
json::Value cfg_stats_to_json(const CfgStats& s);

}  // namespace vi::recomp
