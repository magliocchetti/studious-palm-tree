#include "vi/recomp/cfg.h"

#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <unordered_set>

namespace vi::recomp {

std::string_view to_string(EdgeKind k) {
  switch (k) {
    case EdgeKind::Fallthrough: return "fallthrough";
    case EdgeKind::Jump: return "jump";
    case EdgeKind::CondTaken: return "cond_taken";
    case EdgeKind::CondFallthrough: return "cond_fallthrough";
    case EdgeKind::JumpTable: return "jump_table";
  }
  return "?";
}

std::string_view to_string(Terminator t) {
  switch (t) {
    case Terminator::Fallthrough: return "fallthrough";
    case Terminator::Jmp: return "jmp";
    case Terminator::Jcc: return "jcc";
    case Terminator::Ret: return "ret";
    case Terminator::JumpTable: return "jump_table";
    case Terminator::IndirectJmp: return "indirect_jmp_unresolved";
    case Terminator::ImportJmp: return "import_jmp";
    case Terminator::TailCall: return "tail_call";
    case Terminator::Halt: return "halt";
    case Terminator::Trap: return "trap";
    case Terminator::DecodeError: return "decode_error";
  }
  return "?";
}

const BasicBlock* Function::block_at(uint64_t start) const {
  auto it = std::lower_bound(blocks.begin(), blocks.end(), start,
                             [](const BasicBlock& b, uint64_t s) { return b.start < s; });
  return (it != blocks.end() && it->start == start) ? &*it : nullptr;
}

const JumpTable* Function::jump_table_at(uint64_t jmp_addr) const {
  for (const auto& t : jump_tables)
    if (t.jump_addr == jmp_addr) return &t;
  return nullptr;
}

const Function* Program::function_at(uint64_t entry) const {
  auto it = std::lower_bound(functions.begin(), functions.end(), entry,
                             [](const Function& f, uint64_t e) { return f.entry < e; });
  return (it != functions.end() && it->entry == entry) ? &*it : nullptr;
}

namespace {

using InsnMap = std::map<uint64_t, DecodedInsn>;
using PredMap = std::map<uint64_t, std::vector<uint64_t>>;

// Search limits of the jump-table matcher: instructions walked back from the `jmp` on the unique path, and
// predecessor visits of the all-paths constant check.
constexpr size_t kMaxChainInsns = 96;
constexpr size_t kAllPathsBudget = 20000;

bool is_reg_op(const ZydisDecodedOperand& op) { return op.type == ZYDIS_OPERAND_TYPE_REGISTER; }

bool writes_gpr(const DecodedInsn& d, int gi) {
  for (uint8_t i = 0; i < d.zi.operand_count; ++i) {
    const auto& op = d.ops[i];
    if (is_reg_op(op) && (op.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) && gpr_index(op.reg.value) == gi) return true;
  }
  return false;
}

bool writes_flags(const DecodedInsn& d) {
  const ZydisAccessedFlags* f = d.zi.cpu_flags;
  return f && (f->modified | f->set_0 | f->set_1 | f->undefined) != 0;
}

// Registers a call may clobber (bit i = GPR i). Compiled code follows the platform ABI: Win64 for PE
// (rax rcx rdx r8-r11), System V for ELF (additionally rsi rdi).
uint16_t volatile_mask(const Image& img) { return img.format == ImageFormat::Pe64 ? 0x0F07 : 0x0FC7; }

struct ChainEl {
  const DecodedInsn* d;
  bool via_taken;  // control reaches the next (later) chain element through this branch's taken edge
  bool is_call;    // call: clobbers the volatile registers and the flags
};

// Instructions preceding `from` along the unique predecessor path (fall-through first, else a single
// direct-branch predecessor). Calls are kept (they clobber volatile registers per ABI); stops at
// syscalls, ambiguous joins and loops.
std::vector<ChainEl> backward_chain(const InsnMap& insns, const PredMap& preds, uint64_t from, size_t max) {
  std::vector<ChainEl> chain;
  std::set<uint64_t> visited;
  uint64_t cur = from;
  while (chain.size() < max) {
    const DecodedInsn* prev = nullptr;
    bool via_taken = false;
    auto it = insns.lower_bound(cur);
    if (it != insns.begin()) {
      auto p = std::prev(it);
      if (p->second.insn.next() == cur && p->second.insn.falls_through()) prev = &p->second;
    }
    auto pi = preds.find(cur);
    const bool has_branch_preds = pi != preds.end() && !pi->second.empty();
    // A fall-through predecessor plus branch predecessors is a join: facts proven on the fall-through
    // path alone (index bound, base constant) need not hold on the others -> the path is not unique.
    if (prev && has_branch_preds) break;
    if (!prev) {
      if (!has_branch_preds || pi->second.size() != 1) break;
      auto src = insns.find(pi->second[0]);
      if (src == insns.end()) break;
      prev = &src->second;
      via_taken = true;
    }
    const FlowKind fk = prev->insn.flow;
    if (fk == FlowKind::Syscall || fk == FlowKind::Int) break;
    if (!visited.insert(prev->insn.address).second) break;
    chain.push_back({prev, via_taken, fk == FlowKind::Call || fk == FlowKind::IndirectCall});
    cur = prev->insn.address;
  }
  return chain;
}

bool el_writes(const ChainEl& e, int gi, uint16_t vmask) {
  if (e.is_call && ((vmask >> gi) & 1)) return true;
  return writes_gpr(*e.d, gi);
}

int find_def(const std::vector<ChainEl>& c, size_t from, int gi, uint16_t vmask) {
  for (size_t i = from; i < c.size(); ++i)
    if (el_writes(c[i], gi, vmask)) return static_cast<int>(i);
  return -1;
}

// Constant produced for register `gi` by `lea gi, [rip+X]`, `lea gi, [abs]` or `mov gi, imm`.
std::optional<uint64_t> const_value(const DecodedInsn& d, int gi) {
  const auto& dst = d.ops[0];
  if (!is_reg_op(dst) || gpr_index(dst.reg.value) != gi || reg_width(dst.reg.value) != 64) return std::nullopt;
  const auto& src = d.ops[1];
  if (d.zi.mnemonic == ZYDIS_MNEMONIC_LEA && src.type == ZYDIS_OPERAND_TYPE_MEMORY &&
      src.mem.index == ZYDIS_REGISTER_NONE &&
      (src.mem.base == ZYDIS_REGISTER_RIP || src.mem.base == ZYDIS_REGISTER_NONE)) {
    ZyanU64 a = 0;
    if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.zi, &src, d.insn.address, &a))) return a;
  }
  if (d.zi.mnemonic == ZYDIS_MNEMONIC_MOV && src.type == ZYDIS_OPERAND_TYPE_IMMEDIATE) return src.imm.value.u;
  return std::nullopt;
}

struct EntryLoad {
  int base_gi = -1;  // -1: no base register (absolute table)
  int index_gi = -1;
  uint8_t scale = 0;
  int64_t disp = 0;
  bool is_signed = false;
  unsigned size = 0;  // entry size in bytes
};

// `mov r32, dword [b+i*4+d]` (zero-extending), `movsxd r64, dword [b+i*4+d]` or `mov r64, qword [b+i*8+d]`.
std::optional<EntryLoad> entry_load(const DecodedInsn& d, int gi) {
  const auto& dst = d.ops[0];
  const auto& src = d.ops[1];
  if (!is_reg_op(dst) || gpr_index(dst.reg.value) != gi || src.type != ZYDIS_OPERAND_TYPE_MEMORY) return std::nullopt;
  if (src.mem.type != ZYDIS_MEMOP_TYPE_MEM || src.mem.index == ZYDIS_REGISTER_NONE) return std::nullopt;
  if (src.mem.base == ZYDIS_REGISTER_RIP) return std::nullopt;
  if (src.mem.segment == ZYDIS_REGISTER_FS || src.mem.segment == ZYDIS_REGISTER_GS) return std::nullopt;
  EntryLoad l;
  const unsigned dw = reg_width(dst.reg.value);
  if (d.zi.mnemonic == ZYDIS_MNEMONIC_MOVSXD && dw == 64 && src.size == 32) {
    l.is_signed = true;
    l.size = 4;
  } else if (d.zi.mnemonic == ZYDIS_MNEMONIC_MOV && dw == 32 && src.size == 32) {
    l.size = 4;
  } else if (d.zi.mnemonic == ZYDIS_MNEMONIC_MOV && dw == 64 && src.size == 64) {
    l.size = 8;
  } else {
    return std::nullopt;
  }
  l.base_gi = src.mem.base == ZYDIS_REGISTER_NONE ? -1 : gpr_index(src.mem.base);
  l.index_gi = gpr_index(src.mem.index);
  l.scale = src.mem.scale;
  l.disp = src.mem.disp.has_displacement ? src.mem.disp.value : 0;
  if (l.index_gi < 0 || l.scale != l.size) return std::nullopt;
  return l;
}

struct Bound {
  uint32_t count;
  uint64_t cmp_addr;
};

// Find `cmp a, imm` + the first following conditional branch along the chain that bounds the index
// register used at chain position `load_idx` (-1 = the jmp itself).
std::optional<Bound> find_bound(const std::vector<ChainEl>& chain, int load_idx, int index_gi, uint16_t vmask) {
  for (size_t k = static_cast<size_t>(load_idx + 1); k < chain.size(); ++k) {
    const DecodedInsn& c = *chain[k].d;
    if (c.zi.mnemonic != ZYDIS_MNEMONIC_CMP || !is_reg_op(c.ops[0]) || c.ops[1].type != ZYDIS_OPERAND_TYPE_IMMEDIATE)
      continue;
    const int a = gpr_index(c.ops[0].reg.value);
    if (a < 0) continue;
    // First conditional branch after the cmp (program order = decreasing chain index); flags must survive.
    int jcc = -1;
    bool flags_ok = true;
    for (int m = static_cast<int>(k) - 1; m > load_idx; --m) {
      const ChainEl& e = chain[static_cast<size_t>(m)];
      if (e.d->insn.flow == FlowKind::Jcc) {
        jcc = m;
        break;
      }
      if (e.is_call || writes_flags(*e.d)) {
        flags_ok = false;
        break;
      }
    }
    if (!flags_ok || jcc < 0) continue;
    // Track which registers still hold the compared value up to the entry load.
    std::set<int> eq{a};
    for (int m = static_cast<int>(k) - 1; m > load_idx; --m) {
      const ChainEl& el = chain[static_cast<size_t>(m)];
      const DecodedInsn& e = *el.d;
      const auto mn = e.zi.mnemonic;
      if ((mn == ZYDIS_MNEMONIC_MOV || mn == ZYDIS_MNEMONIC_MOVSXD || mn == ZYDIS_MNEMONIC_MOVZX) && is_reg_op(e.ops[0]) &&
          is_reg_op(e.ops[1])) {
        const int dst = gpr_index(e.ops[0].reg.value), src = gpr_index(e.ops[1].reg.value);
        if (eq.count(src)) eq.insert(dst);
        else eq.erase(dst);
        continue;
      }
      // cbw/cwde/cdqe sign-extend the accumulator in place: an index already bounded (unsigned) by the
      // cmp+ja keeps its value.
      if (mn == ZYDIS_MNEMONIC_CDQE || mn == ZYDIS_MNEMONIC_CWDE || mn == ZYDIS_MNEMONIC_CBW) continue;
      for (auto it = eq.begin(); it != eq.end();) {
        if (el_writes(el, *it, vmask)) it = eq.erase(it);
        else ++it;
      }
    }
    if (!eq.count(index_gi)) continue;
    const unsigned w = c.ops[0].size;
    const uint64_t mask = w >= 64 ? ~0ull : ((1ull << w) - 1);
    const uint64_t imm = c.ops[1].imm.value.u & mask;
    const auto jm = chain[static_cast<size_t>(jcc)].d->zi.mnemonic;
    const bool taken = chain[static_cast<size_t>(jcc)].via_taken;
    uint64_t count = 0;
    if (!taken && jm == ZYDIS_MNEMONIC_JNBE) count = imm + 1;      // ja default  -> idx <= imm
    else if (!taken && jm == ZYDIS_MNEMONIC_JNB) count = imm;      // jae default -> idx <  imm
    else if (taken && jm == ZYDIS_MNEMONIC_JBE) count = imm + 1;   // jbe dispatch
    else if (taken && jm == ZYDIS_MNEMONIC_JB) count = imm;        // jb dispatch
    else return std::nullopt;
    if (count > UINT32_MAX) return std::nullopt;
    return Bound{static_cast<uint32_t>(count), c.insn.address};
  }
  return std::nullopt;
}

// All-paths reaching-constant check: walking backwards from `resume` over every predecessor path
// (fall-through + recorded branch/jump-table predecessors), each path must hit a definition of `gi`
// that yields the same constant before reaching the function entry. Calls are transparent only for
// callee-saved registers (platform ABI).
std::optional<uint64_t> all_paths_const(const InsnMap& insns, const PredMap& preds, uint64_t entry, uint64_t resume,
                                        int gi, uint16_t vmask) {
  std::optional<uint64_t> value;
  std::set<uint64_t> visited;
  std::vector<uint64_t> work{resume};
  size_t budget = kAllPathsBudget;
  while (!work.empty()) {
    const uint64_t cur = work.back();
    work.pop_back();
    if (!visited.insert(cur).second) continue;
    if (cur == entry || --budget == 0) return std::nullopt;  // value would come from the caller
    std::vector<const DecodedInsn*> ps;
    auto it = insns.lower_bound(cur);
    if (it != insns.begin()) {
      auto p = std::prev(it);
      if (p->second.insn.next() == cur && p->second.insn.falls_through()) ps.push_back(&p->second);
    }
    if (auto pi = preds.find(cur); pi != preds.end())
      for (uint64_t a : pi->second)
        if (auto s = insns.find(a); s != insns.end()) ps.push_back(&s->second);
    if (ps.empty()) return std::nullopt;
    for (const DecodedInsn* d : ps) {
      const FlowKind fk = d->insn.flow;
      if ((fk == FlowKind::Call || fk == FlowKind::IndirectCall) && ((vmask >> gi) & 1)) return std::nullopt;
      if (fk == FlowKind::Syscall || fk == FlowKind::Int) return std::nullopt;
      if (writes_gpr(*d, gi)) {
        auto c = const_value(*d, gi);
        if (!c || (value && *value != *c)) return std::nullopt;
        value = c;
        continue;
      }
      work.push_back(d->insn.address);
    }
  }
  return value;
}

// Value of a register that is a constant at chain position `from`: the nearest definition on the chain
// must be `lea r, [rip+X]` / `mov r, imm`; without one on the chain, every path further back must agree
// (all_paths_const). MSVC keeps __ImageBase in a callee-saved register across calls and loops.
std::optional<uint64_t> reg_const(const std::vector<ChainEl>& chain, size_t from, int gi, uint16_t vmask,
                                  const InsnMap& insns, const PredMap& preds, uint64_t entry, uint64_t jmp_addr) {
  const int d = find_def(chain, from, gi, vmask);
  if (d >= 0) {
    const ChainEl& e = chain[static_cast<size_t>(d)];
    if (e.is_call) return std::nullopt;
    return const_value(*e.d, gi);
  }
  const uint64_t resume = chain.empty() ? jmp_addr : chain.back().d->insn.address;
  return all_paths_const(insns, preds, entry, resume, gi, vmask);
}

Result<JumpTable> resolve_jump_table(const Image& img, const InsnMap& insns, const PredMap& preds, uint64_t entry,
                                     uint64_t jmp_addr, uint32_t max_entries) {
  const DecodedInsn& j = insns.at(jmp_addr);
  const uint16_t vm = volatile_mask(img);
  const auto chain = backward_chain(insns, preds, jmp_addr, kMaxChainInsns);
  const auto& op = j.ops[0];
  EntryLoad li;
  int load_idx = -1;
  uint64_t add_val = 0;
  bool relative = true;

  if (is_reg_op(op)) {
    const int T = gpr_index(op.reg.value);
    if (T < 0 || reg_width(op.reg.value) != 64) return make_error("jump register is not a 64-bit GPR", jmp_addr);
    const int ia = find_def(chain, 0, T, vm);
    if (ia < 0 || chain[static_cast<size_t>(ia)].is_call)
      return make_error("no definition of the jump register on a unique path", jmp_addr);
    const DecodedInsn& ad = *chain[static_cast<size_t>(ia)].d;
    if (ad.zi.mnemonic == ZYDIS_MNEMONIC_ADD && is_reg_op(ad.ops[0]) && is_reg_op(ad.ops[1]) &&
        reg_width(ad.ops[1].reg.value) == 64) {
      const int X = gpr_index(ad.ops[1].reg.value);
      const size_t from = static_cast<size_t>(ia) + 1;
      bool ok = false;
      for (int attempt = 0; attempt < 2 && !ok; ++attempt) {
        const int lr = attempt == 0 ? T : X, cr = attempt == 0 ? X : T;
        const int ld = find_def(chain, from, lr, vm);
        if (ld < 0 || chain[static_cast<size_t>(ld)].is_call) continue;
        auto l = entry_load(*chain[static_cast<size_t>(ld)].d, lr);
        if (!l || l->size != 4) continue;
        auto c = reg_const(chain, from, cr, vm, insns, preds, entry, jmp_addr);
        if (!c) continue;
        li = *l;
        load_idx = ld;
        add_val = *c;
        ok = true;
      }
      if (!ok) return make_error("add-based dispatch without recognizable entry load + constant base", jmp_addr);
    } else if (auto l = entry_load(ad, T); l && l->size == 8) {
      li = *l;
      load_idx = ia;
      relative = false;
    } else if (auto c = const_value(ad, T)) {
      // `lea r, [rip+X]; jmp r`: a computed but constant target.
      if (!img.is_executable(*c)) return make_error("constant jump target is not executable", jmp_addr);
      JumpTable jt;
      jt.jump_addr = jmp_addr;
      jt.constant_target = true;
      jt.entry_count = 1;
      jt.entry_size = 0;
      jt.targets.push_back(*c);
      return jt;
    } else {
      return make_error("unrecognized definition of the jump register", ad.insn.address);
    }
  } else if (op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.size == 64 && op.mem.index != ZYDIS_REGISTER_NONE &&
             op.mem.scale == 8 && op.mem.base != ZYDIS_REGISTER_RIP) {
    li.base_gi = op.mem.base == ZYDIS_REGISTER_NONE ? -1 : gpr_index(op.mem.base);
    li.index_gi = gpr_index(op.mem.index);
    li.scale = 8;
    li.size = 8;
    li.disp = op.mem.disp.has_displacement ? op.mem.disp.value : 0;
    relative = false;
  } else {
    return make_error("indirect jump form not handled (e.g. jmp through a data/function-pointer slot)", jmp_addr);
  }

  uint64_t base_val = 0;
  if (li.base_gi >= 0) {
    auto c = reg_const(chain, static_cast<size_t>(load_idx + 1), li.base_gi, vm, insns, preds, entry, jmp_addr);
    if (!c) return make_error("table base register is not a provable constant (lea rip / mov imm)", jmp_addr);
    base_val = *c;
  }

  JumpTable jt;
  jt.jump_addr = jmp_addr;
  jt.table_addr = base_val + static_cast<uint64_t>(li.disp);
  jt.base = relative ? add_val : 0;
  jt.entry_size = li.size;
  jt.signed_entries = li.is_signed;

  // Two-level form: the dword index comes from `movzx r32, byte [b2 + i2 + d2]` (MSVC sparse switch).
  uint32_t entry_count = 0;
  const int idx_def = find_def(chain, static_cast<size_t>(load_idx + 1), li.index_gi, vm);
  const DecodedInsn* idd = idx_def >= 0 && !chain[static_cast<size_t>(idx_def)].is_call ? chain[static_cast<size_t>(idx_def)].d : nullptr;
  if (idd && idd->zi.mnemonic == ZYDIS_MNEMONIC_MOVZX && is_reg_op(idd->ops[0]) &&
      idd->ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY && idd->ops[1].size == 8 && idd->ops[1].mem.scale <= 1 &&
      idd->ops[1].mem.index != ZYDIS_REGISTER_NONE && idd->ops[1].mem.base != ZYDIS_REGISTER_RIP) {
    const auto& m2 = idd->ops[1].mem;
    const int i2 = gpr_index(m2.index);
    uint64_t b2 = 0;
    if (m2.base != ZYDIS_REGISTER_NONE) {
      auto c = reg_const(chain, static_cast<size_t>(idx_def + 1), gpr_index(m2.base), vm, insns, preds, entry, jmp_addr);
      if (!c) return make_error("index-table base register is not a provable constant", jmp_addr);
      b2 = *c;
    }
    auto bound = find_bound(chain, idx_def, i2, vm);
    if (!bound) return make_error("no bounds check found for the two-level switch index", jmp_addr);
    if (bound->count == 0 || bound->count > max_entries) return make_error("index table size out of range", jmp_addr);
    jt.index_table_addr = b2 + static_cast<uint64_t>(m2.disp.has_displacement ? m2.disp.value : 0);
    jt.index_entries = bound->count;
    jt.bound_check_addr = bound->cmp_addr;
    uint32_t max_slot = 0;
    for (uint32_t k = 0; k < jt.index_entries; ++k) {
      auto v = img.read_value<uint8_t>(jt.index_table_addr + k);
      if (!v) return make_error("index table entry unreadable", jt.index_table_addr + k);
      max_slot = std::max<uint32_t>(max_slot, *v);
    }
    entry_count = max_slot + 1;
  } else {
    auto bound = find_bound(chain, load_idx, li.index_gi, vm);
    if (!bound) return make_error("no bounds check (cmp idx, N + ja/jae/jbe/jb) found for the index", jmp_addr);
    entry_count = bound->count;
    jt.bound_check_addr = bound->cmp_addr;
  }
  if (entry_count == 0 || entry_count > max_entries) return make_error("jump table entry count out of range", jmp_addr);
  jt.entry_count = entry_count;
  for (uint32_t k = 0; k < jt.entry_count; ++k) {
    const uint64_t ea = jt.table_addr + static_cast<uint64_t>(k) * li.scale;
    uint64_t target = 0;
    if (li.size == 4) {
      auto v = img.read_value<uint32_t>(ea);
      if (!v) return make_error("jump table entry unreadable", ea);
      const uint64_t e = li.is_signed ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(*v))) : *v;
      target = add_val + e;
    } else {
      auto v = img.read_value<uint64_t>(ea);
      if (!v) return make_error("jump table entry unreadable", ea);
      target = *v;
    }
    if (!img.is_executable(target)) return make_error("jump table entry targets non-executable memory", ea);
    jt.targets.push_back(target);
  }
  return jt;
}

Function explore_function(const Image& img, const Decoder& dec, uint64_t entry,
                          const std::unordered_set<uint64_t>& known, const CfgOptions& opt) {
  Function f;
  f.entry = entry;
  f.name = img.name_at(entry);
  InsnMap insns;
  PredMap preds;
  std::set<uint64_t> leaders{entry};
  std::deque<uint64_t> work{entry};
  std::vector<uint64_t> indirect;
  std::map<uint64_t, uint64_t> tail;
  std::map<uint64_t, JumpTable> tables;
  std::set<uint64_t> import_jmps;
  bool limit_hit = false;

  auto explore = [&] {
    while (!work.empty()) {
      uint64_t a = work.front();
      work.pop_front();
      for (;;) {
        if (insns.count(a)) break;
        auto it = insns.lower_bound(a);
        if (it != insns.begin()) {
          auto p = std::prev(it);
          if (p->second.insn.next() > a) {
            f.errors.push_back("control flow into the middle of the instruction at " + hex_addr(p->first) + " (target " +
                               hex_addr(a) + ")");
            break;
          }
        }
        if (!img.is_executable(a)) {
          f.errors.push_back("control flow reaches non-executable address " + hex_addr(a));
          break;
        }
        DecodedInsn d;
        if (!dec.decode_at(img, a, d)) {
          f.errors.push_back("undecodable bytes at " + hex_addr(a));
          break;
        }
        if (it != insns.end() && d.insn.next() > it->first) {
          f.errors.push_back("instruction at " + hex_addr(a) + " overlaps the instruction at " + hex_addr(it->first));
          break;
        }
        if (insns.size() >= opt.max_insns_per_function) {
          limit_hit = true;
          work.clear();
          return;
        }
        auto pos = insns.emplace(a, std::move(d)).first;
        const Insn& in = pos->second.insn;
        if (in.flow == FlowKind::Jcc && in.has_target) {
          leaders.insert(in.target);
          leaders.insert(in.next());
          preds[in.target].push_back(a);
          work.push_back(in.target);
          a = in.next();
          continue;
        }
        if (in.flow == FlowKind::Jmp && in.has_target) {
          if (in.target != entry && known.count(in.target)) {
            tail[a] = in.target;
          } else {
            leaders.insert(in.target);
            preds[in.target].push_back(a);
            work.push_back(in.target);
          }
          break;
        }
        if (in.flow == FlowKind::IndirectJmp) {
          indirect.push_back(a);
          break;
        }
        if (!in.falls_through()) break;
        a = in.next();
      }
    }
  };

  explore();
  for (size_t k = 0; k < indirect.size() && !limit_hit; ++k) {
    const uint64_t a = indirect[k];
    const DecodedInsn& d = insns.at(a);
    if (d.insn.has_mem_slot && img.import_for_slot(d.insn.mem_slot)) {
      import_jmps.insert(a);
      continue;
    }
    auto jt = resolve_jump_table(img, insns, preds, entry, a, opt.max_jump_table_entries);
    if (!jt) {
      f.unresolved_jumps.push_back(a);
      f.notes.push_back("unresolved indirect jump at " + hex_addr(a) + ": " + jt.error().message);
      continue;
    }
    std::set<uint64_t> uniq(jt->targets.begin(), jt->targets.end());
    for (uint64_t t : uniq) {
      leaders.insert(t);
      preds[t].push_back(a);
      work.push_back(t);
    }
    tables.emplace(a, std::move(*jt));
    explore();
  }
  // Code reached only through a table (e.g. a case body jumping back into the dispatch sequence) can add
  // predecessors that invalidate a bound/base proven earlier: re-check every table on the final graph.
  for (auto it = tables.begin(); it != tables.end();) {
    auto again = resolve_jump_table(img, insns, preds, entry, it->first, opt.max_jump_table_entries);
    if (again && again->targets == it->second.targets) {
      ++it;
      continue;
    }
    f.unresolved_jumps.push_back(it->first);
    f.notes.push_back("unresolved indirect jump at " + hex_addr(it->first) + ": jump table not stable after full exploration (" +
                      (again ? std::string("different targets") : again.error().message) + ")");
    it = tables.erase(it);
  }
  if (limit_hit) f.errors.push_back("instruction limit reached; function truncated");

  // ---- basic blocks ----
  auto close_block = [&](BasicBlock& b, Terminator t) {
    b.term = t;
    f.blocks.push_back(std::move(b));
    b = BasicBlock{};
  };
  BasicBlock cur;
  bool open = false;
  uint64_t expect = 0;
  for (auto& [a, d] : insns) {
    const Insn& in = d.insn;
    if (open && (a != expect || leaders.count(a)))
      close_block(cur, (a == expect) ? Terminator::Fallthrough : Terminator::DecodeError);
    if (open && a != expect) open = false;
    if (!open || cur.insns.empty()) {
      cur = BasicBlock{};
      cur.start = a;
      open = true;
    }
    cur.insns.push_back(in);
    cur.end = in.next();
    expect = in.next();
    if (in.ends_block()) {
      Terminator t = Terminator::Fallthrough;
      switch (in.flow) {
        case FlowKind::Jcc: t = Terminator::Jcc; break;
        case FlowKind::Jmp: t = tail.count(a) ? Terminator::TailCall : Terminator::Jmp; break;
        case FlowKind::IndirectJmp:
          t = tables.count(a) ? Terminator::JumpTable : import_jmps.count(a) ? Terminator::ImportJmp : Terminator::IndirectJmp;
          break;
        case FlowKind::Ret: t = Terminator::Ret; break;
        case FlowKind::Halt: t = Terminator::Halt; break;
        case FlowKind::Int: t = Terminator::Trap; break;
        default: break;
      }
      close_block(cur, t);
      open = false;
    }
  }
  if (open && !cur.insns.empty()) close_block(cur, insns.count(expect) ? Terminator::Fallthrough : Terminator::DecodeError);

  // ---- successors / edges ----
  for (auto& b : f.blocks) {
    const Insn& last = b.insns.back();
    auto add = [&](uint64_t to, EdgeKind k) {
      if (!insns.count(to)) return;
      if (std::find(b.succs.begin(), b.succs.end(), to) == b.succs.end()) b.succs.push_back(to);
      f.edges.push_back({b.start, to, k});
    };
    switch (b.term) {
      case Terminator::Fallthrough: add(b.end, EdgeKind::Fallthrough); break;
      case Terminator::Jcc:
        add(last.target, EdgeKind::CondTaken);
        add(last.next(), EdgeKind::CondFallthrough);
        break;
      case Terminator::Jmp: add(last.target, EdgeKind::Jump); break;
      case Terminator::JumpTable: {
        std::set<uint64_t> uniq(tables.at(last.address).targets.begin(), tables.at(last.address).targets.end());
        for (uint64_t t : uniq) add(t, EdgeKind::JumpTable);
        break;
      }
      default: break;
    }
  }

  // ---- calls ----
  for (auto& [a, d] : insns) {
    const Insn& in = d.insn;
    if (in.flow == FlowKind::Call && in.has_target) {
      f.calls.push_back({a, in.target, true, false, {}});
    } else if (in.flow == FlowKind::IndirectCall) {
      const Import* im = in.has_mem_slot ? img.import_for_slot(in.mem_slot) : nullptr;
      if (im) f.calls.push_back({a, in.mem_slot, false, true, im->library + "!" + (im->by_ordinal ? "#" + std::to_string(im->ordinal) : im->name)});
      else f.unresolved_calls.push_back(a);
    }
  }
  for (auto& [a, t] : tail) f.tail_calls.emplace_back(a, t);
  for (auto& [a, t] : tables) f.jump_tables.push_back(std::move(t));
  f.insn_count = insns.size();
  return f;
}

}  // namespace

Program recover_cfg(const Image& img, const CfgOptions& opt) {
  Decoder dec;
  std::map<uint64_t, std::vector<HintSource>> roots;
  std::unordered_set<uint64_t> known;
  for (const auto& h : img.function_hints) {
    bool use = false;
    switch (h.source) {
      case HintSource::Entry: use = opt.use_entry; break;
      case HintSource::Export: use = opt.use_exports; break;
      case HintSource::Symbol: use = opt.use_symbols; break;
      case HintSource::Pdata: use = opt.use_pdata; break;
      default: use = opt.use_other_hints; break;
    }
    if (!use || !img.is_executable(h.addr)) continue;
    known.insert(h.addr);
    if (!opt.only_extra_roots) {
      auto& v = roots[h.addr];
      if (std::find(v.begin(), v.end(), h.source) == v.end()) v.push_back(h.source);
    }
  }
  for (uint64_t r : opt.extra_roots) {
    if (!img.is_executable(r)) continue;
    known.insert(r);
    roots[r].push_back(HintSource::User);
  }

  Program p;
  p.stats.roots = roots.size();
  std::map<uint64_t, Function> funcs;
  std::deque<uint64_t> work;
  for (auto& [a, _] : roots) work.push_back(a);
  bool grew = false;
  while (!work.empty() && funcs.size() < opt.max_functions) {
    const uint64_t a = work.front();
    work.pop_front();
    if (funcs.count(a)) continue;
    Function f = explore_function(img, dec, a, known, opt);
    if (opt.follow_calls) {
      for (const auto& c : f.calls) {
        if (!c.direct || !img.is_executable(c.target)) continue;
        auto& v = roots[c.target];
        if (std::find(v.begin(), v.end(), HintSource::CallTarget) == v.end()) v.push_back(HintSource::CallTarget);
        if (known.insert(c.target).second) grew = true;
        if (!funcs.count(c.target)) work.push_back(c.target);
      }
    }
    funcs.emplace(a, std::move(f));
  }
  // Starts discovered late (call targets) can turn earlier jumps into tail calls: re-explore once so
  // every function is bounded by the final start set.
  if (grew)
    for (auto& [a, f] : funcs) f = explore_function(img, dec, a, known, opt);

  for (auto& [a, f] : funcs) {
    f.sources = roots[a];
    auto& s = p.stats;
    ++s.functions;
    s.blocks += f.blocks.size();
    s.instructions += f.insn_count;
    s.edges += f.edges.size();
    for (const auto& c : f.calls) (c.import ? s.import_calls : s.direct_calls)++;
    s.unresolved_indirect_calls += f.unresolved_calls.size();
    s.unresolved_indirect_jumps += f.unresolved_jumps.size();
    s.jump_tables += f.jump_tables.size();
    for (const auto& t : f.jump_tables) s.jump_table_entries += t.entry_count;
    s.tail_calls += f.tail_calls.size();
    for (const auto& b : f.blocks)
      if (b.term == Terminator::ImportJmp) ++s.import_jumps;
    if (!f.errors.empty()) ++s.functions_with_errors;
    p.functions.push_back(std::move(f));
  }
  return p;
}

json::Value cfg_stats_to_json(const CfgStats& s) {
  json::Value j = json::Value::object();
  j["roots"] = s.roots;
  j["functions"] = s.functions;
  j["blocks"] = s.blocks;
  j["instructions"] = s.instructions;
  j["edges"] = s.edges;
  j["direct_calls"] = s.direct_calls;
  j["import_calls"] = s.import_calls;
  j["unresolved_indirect_calls"] = s.unresolved_indirect_calls;
  j["unresolved_indirect_jumps"] = s.unresolved_indirect_jumps;
  j["import_jumps"] = s.import_jumps;
  j["jump_tables"] = s.jump_tables;
  j["jump_table_entries"] = s.jump_table_entries;
  j["tail_calls"] = s.tail_calls;
  j["functions_with_errors"] = s.functions_with_errors;
  return j;
}

json::Value cfg_to_json(const Program& p, const Image& img, bool include_insns) {
  using json::Value;
  Value j = Value::object();
  j["format"] = std::string(to_string(img.format));
  j["image_base"] = hex_addr(img.image_base);
  j["stats"] = cfg_stats_to_json(p.stats);
  Value funcs = Value::array();
  for (const auto& f : p.functions) {
    Value o = Value::object();
    o["entry"] = hex_addr(f.entry);
    o["name"] = f.name;
    Value src = Value::array();
    for (auto s : f.sources) src.push(std::string(to_string(s)));
    o["sources"] = std::move(src);
    o["insn_count"] = static_cast<uint64_t>(f.insn_count);
    Value blocks = Value::array();
    for (const auto& b : f.blocks) {
      Value bo = Value::object();
      bo["start"] = hex_addr(b.start);
      bo["end"] = hex_addr(b.end);
      bo["insn_count"] = static_cast<uint64_t>(b.insns.size());
      bo["term"] = std::string(to_string(b.term));
      Value succ = Value::array();
      for (auto s : b.succs) succ.push(hex_addr(s));
      bo["succs"] = std::move(succ);
      if (include_insns) {
        Value ins = Value::array();
        for (const auto& i : b.insns) ins.push(insn_to_json(i));
        bo["insns"] = std::move(ins);
      }
      blocks.push(std::move(bo));
    }
    o["blocks"] = std::move(blocks);
    Value edges = Value::array();
    for (const auto& e : f.edges) {
      Value eo = Value::object();
      eo["from"] = hex_addr(e.from);
      eo["to"] = hex_addr(e.to);
      eo["kind"] = std::string(to_string(e.kind));
      edges.push(std::move(eo));
    }
    o["edges"] = std::move(edges);
    Value calls = Value::array();
    for (const auto& c : f.calls) {
      Value co = Value::object();
      co["addr"] = hex_addr(c.addr);
      co["kind"] = c.import ? "import" : "direct";
      co["target"] = hex_addr(c.target);
      if (c.import) co["import"] = c.import_name;
      calls.push(std::move(co));
    }
    o["calls"] = std::move(calls);
    Value tails = Value::array();
    for (auto& [a, t] : f.tail_calls) {
      Value to = Value::object();
      to["addr"] = hex_addr(a);
      to["target"] = hex_addr(t);
      tails.push(std::move(to));
    }
    o["tail_calls"] = std::move(tails);
    Value jts = Value::array();
    for (const auto& t : f.jump_tables) {
      Value to = Value::object();
      to["jump"] = hex_addr(t.jump_addr);
      to["table"] = hex_addr(t.table_addr);
      to["base"] = hex_addr(t.base);
      to["entries"] = t.entry_count;
      to["entry_size"] = t.entry_size;
      to["signed"] = t.signed_entries;
      to["bound_check"] = hex_addr(t.bound_check_addr);
      if (t.index_table_addr) {
        to["index_table"] = hex_addr(t.index_table_addr);
        to["index_entries"] = t.index_entries;
      }
      if (t.constant_target) to["constant_target"] = true;
      Value tg = Value::array();
      for (auto a : t.targets) tg.push(hex_addr(a));
      to["targets"] = std::move(tg);
      jts.push(std::move(to));
    }
    o["jump_tables"] = std::move(jts);
    Value uj = Value::array();
    for (auto a : f.unresolved_jumps) uj.push(hex_addr(a));
    o["unresolved_jumps"] = std::move(uj);
    Value uc = Value::array();
    for (auto a : f.unresolved_calls) uc.push(hex_addr(a));
    o["unresolved_calls"] = std::move(uc);
    Value errs = Value::array();
    for (const auto& e : f.errors) errs.push(e);
    o["errors"] = std::move(errs);
    Value notes = Value::array();
    for (const auto& n : f.notes) notes.push(n);
    o["notes"] = std::move(notes);
    funcs.push(std::move(o));
  }
  j["functions"] = std::move(funcs);
  return j;
}

}  // namespace vi::recomp
