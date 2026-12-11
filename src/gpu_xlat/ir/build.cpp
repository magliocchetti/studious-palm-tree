// translate(): decode -> CFG from the machine branches -> per-instruction semantics -> SSA (Braun et al. 2013:
// variables read through readVariable / readVariableRecursive, incomplete phis in unsealed blocks, trivial phis removed
// once the whole function is built).
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "vi/gpu_xlat/ir.h"
#include "vi/gpu_xlat/semantics.h"

namespace vi::gpu_xlat::ir {

namespace {

std::string hex(uint64_t v) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
  return buf;
}

std::string lower(const char* s) {
  std::string out(s);
  for (char& c : out) c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
  return out;
}

const Operand* label_of(const Instruction& inst) {
  for (size_t i = 0; i < inst.nops; ++i) {
    if (inst.ops[i].kind == OperandKind::Label) return &inst.ops[i];
  }
  return nullptr;
}

bool is_branch(const Instruction& inst) { return (inst.flags & isa::inst_flag::Branch) != 0 && label_of(inst); }
bool is_conditional(const Instruction& inst) { return (inst.flags & isa::inst_flag::ConditionalBranch) != 0; }
bool ends_program(const Instruction& inst) { return (inst.flags & isa::inst_flag::ProgramTerminator) != 0; }

// Machine-code blocks: [first, last] instruction indices and successor block indices.
struct MachineBlock {
  size_t first = 0;
  size_t last = 0;
  std::vector<uint32_t> succs;
  bool conditional = false;  // ends with a two-way conditional branch
};

std::expected<std::vector<MachineBlock>, Error> build_cfg(const std::vector<Instruction>& code) {
  const size_t n = code.size();
  auto index_of = [&](uint64_t pc) -> size_t {
    const auto it =
        std::lower_bound(code.begin(), code.end(), pc, [](const Instruction& i, uint64_t p) { return i.pc < p; });
    return it != code.end() && it->pc == pc ? static_cast<size_t>(it - code.begin()) : n;
  };
  std::vector<uint8_t> leader(n, 0);
  leader[0] = 1;
  for (size_t i = 0; i < n; ++i) {
    const Instruction& in = code[i];
    if (is_branch(in)) {
      const uint64_t target = branch_target(in, *label_of(in));
      const size_t t = index_of(target);
      if (t == n) {
        return std::unexpected(Error{"branch target " + hex(target) + " is not an instruction of the kernel", in.pc});
      }
      leader[t] = 1;
    }
    if ((is_branch(in) || ends_program(in)) && i + 1 < n) leader[i + 1] = 1;
  }
  std::vector<uint32_t> block_of(n);
  std::vector<MachineBlock> blocks;
  for (size_t i = 0; i < n; ++i) {
    if (leader[i]) blocks.push_back({i, i, {}, false});
    blocks.back().last = i;
    block_of[i] = static_cast<uint32_t>(blocks.size() - 1);
  }
  for (MachineBlock& b : blocks) {
    const Instruction& in = code[b.last];
    const bool has_next = b.last + 1 < n;
    if (ends_program(in)) continue;
    if (!is_branch(in) || is_conditional(in)) {
      if (!has_next) return std::unexpected(Error{"control flow falls off the end of the kernel", in.pc});
    }
    if (is_branch(in)) {
      const uint32_t taken = block_of[index_of(branch_target(in, *label_of(in)))];
      b.succs.push_back(taken);
      if (is_conditional(in) && block_of[b.last + 1] != taken) {
        b.succs.push_back(block_of[b.last + 1]);
        b.conditional = true;
      }
    } else {
      b.succs.push_back(block_of[b.last + 1]);
    }
  }
  // Keep the blocks reachable from the entry, in machine-code order (s_code_end padding never reaches the CFG: the
  // kernel's code ends at its symbol size).
  std::vector<uint8_t> live(blocks.size(), 0);
  std::vector<uint32_t> work{0};
  live[0] = 1;
  while (!work.empty()) {
    const uint32_t b = work.back();
    work.pop_back();
    for (uint32_t s : blocks[b].succs) {
      if (!live[s]) {
        live[s] = 1;
        work.push_back(s);
      }
    }
  }
  std::vector<uint32_t> renumber(blocks.size(), 0);
  std::vector<MachineBlock> kept;
  for (size_t b = 0; b < blocks.size(); ++b) {
    if (!live[b]) continue;
    renumber[b] = static_cast<uint32_t>(kept.size());
    kept.push_back(std::move(blocks[b]));
  }
  for (MachineBlock& b : kept) {
    for (uint32_t& s : b.succs) s = renumber[s];
    // The entry block defines the launch state (and is sealed before any block is filled), so it cannot also be a
    // loop header.
    if (std::find(b.succs.begin(), b.succs.end(), 0u) != b.succs.end()) {
      const Instruction& in = code[b.last];
      return std::unexpected(Error{std::string(in.name) + " (" + lower(in.name) +
                                       "): a branch to the kernel's first instruction is not supported",
                                   in.pc});
    }
  }
  return kept;
}

class Builder final : public Lowering {
 public:
  Builder(Kernel& k, const std::vector<Instruction>& code, std::vector<MachineBlock> mblocks)
      : k_(k), code_(code), mblocks_(std::move(mblocks)) {}

  std::expected<void, Error> run() {
    const size_t nb = mblocks_.size();
    k_.blocks.resize(nb);
    for (uint32_t b = 0; b < nb; ++b) {
      Block& blk = k_.blocks[b];
      blk.pc = code_[mblocks_[b].first].pc;
      blk.end_pc = code_[mblocks_[b].last].pc + code_[mblocks_[b].last].size;
      blk.succs = mblocks_[b].succs;
      for (uint32_t s : blk.succs) k_.blocks[s].preds.push_back(b);
    }
    defs_.assign(nb, std::vector<ValueId>(kVarCount, kNoValue));
    sealed_.assign(nb, 0);
    filled_.assign(nb, 0);
    incomplete_.assign(nb, {});
    sealed_[k_.entry] = 1;

    cur_ = k_.entry;
    pc_ = k_.info.code_pc;
    emit_launch_state();
    for (uint32_t b = 0; b < nb; ++b) {
      cur_ = b;
      if (auto r = fill(b); !r) return r;
      filled_[b] = 1;
      for (uint32_t c = 0; c < nb; ++c) {
        if (sealed_[c]) continue;
        const auto& preds = k_.blocks[c].preds;
        if (std::all_of(preds.begin(), preds.end(), [&](uint32_t p) { return filled_[p] != 0; })) seal(c);
      }
    }
    remove_trivial_phis();
    Block& entry = k_.blocks[k_.entry];
    entry.body.insert(entry.body.begin(), undefs_.begin(), undefs_.end());
    return {};
  }

  // ---- Lowering
  ValueId emit(Op op, Type type, std::initializer_list<ValueId> args, uint64_t imm, uint32_t aux) override {
    const ValueId id = new_inst(op, type, cur_);
    Inst& in = k_.insts[id];
    in.args.assign(args.begin(), args.end());
    in.imm = imm;
    in.aux = aux;
    k_.blocks[cur_].body.push_back(id);
    return id;
  }

  ValueId read(Var v) override {
    if (v >= kVarCount) {
      fail("variable out of range");
      return undef(Type::I32);
    }
    return read_in(v, cur_);
  }

  void write(Var v, ValueId value) override {
    const Type t = value < k_.insts.size() ? k_.insts[value].type : Type::None;
    const bool ok = v == kVarScc ? t == Type::I1 : (t == Type::I32 || t == Type::LaneMask32);
    if (v >= kVarCount || !ok) {
      fail("internal: ill-typed register write");
      return;
    }
    defs_[cur_][v] = value;
  }

  void branch_if(ValueId cond) override { cond_ = cond; }
  void fail(std::string message) override {
    if (error_.empty()) error_ = std::move(message);
  }
  bool failed() const override { return !error_.empty(); }
  const Kernel& kernel() const override { return k_; }

 private:
  ValueId new_inst(Op op, Type type, uint32_t block) {
    Inst in;
    in.op = op;
    in.type = type;
    in.pc = pc_;
    in.block = block;
    k_.insts.push_back(std::move(in));
    return static_cast<ValueId>(k_.insts.size() - 1);
  }

  ValueId undef(Type t) {
    const ValueId id = new_inst(Op::Undef, t, k_.entry);
    k_.insts[id].pc = k_.info.code_pc;
    undefs_.push_back(id);
    return id;
  }

  // Initial SGPR / VGPR / EXEC state (ISA guide §3.12.2, p.25): user SGPRs packed from s0 in the fixed order private
  // segment buffer (4), kernarg segment pointer (2) - the only user SGPRs kernel_info() accepts - then the enabled
  // work-group ids; v0..v2 = work-item ids X, Y, Z when enabled.
  void emit_launch_state() {
    const KernelInfo& i = k_.info;
    auto input = [&](InputKind kind, uint64_t component, Type t) {
      return emit(Op::Input, t, {}, component, static_cast<uint32_t>(kind));
    };
    Var s = 0;
    if (i.private_segment_buffer) {
      for (uint64_t d = 0; d < 4; ++d) write(s++, input(InputKind::PrivateSegmentBuffer, d, Type::I32));
    }
    if (i.kernarg_segment_ptr) {
      write(s++, input(InputKind::KernargSegmentPtr, 0, Type::I32));
      write(s++, input(InputKind::KernargSegmentPtr, 1, Type::I32));
    }
    for (uint64_t d = 0; d < 3; ++d) {
      if (i.workgroup_id[d]) write(s++, input(InputKind::WorkgroupId, d, Type::I32));
    }
    for (uint64_t d = 0; d < i.workitem_id_dims; ++d) {
      write(static_cast<Var>(kVarVgpr0 + d), input(InputKind::WorkitemId, d, Type::I32));
    }
    write(kVarExecLo, input(InputKind::LaunchExec, 0, Type::LaneMask32));
  }

  // Refuses encoding controls no semantics entry models: output modifiers, clamping, OPSEL, DPP.
  void check_controls(const Instruction& in) {
    using isa::FieldId;
    if (in.variant == isa::Variant::Dpp8 || in.variant == isa::Variant::Dpp16) fail("DPP is not supported");
    for (FieldId f : {FieldId::CLAMP, FieldId::OMOD, FieldId::OP_SEL}) {
      if (field_value(in, f).value_or(0) != 0) fail("CLAMP / OMOD / OP_SEL controls are not supported");
    }
  }

  std::expected<void, Error> fill(uint32_t b) {
    const MachineBlock& mb = mblocks_[b];
    for (size_t i = mb.first; i <= mb.last; ++i) {
      const Instruction& in = code_[i];
      pc_ = in.pc;
      cond_ = kNoValue;
      check_controls(in);
      find_semantics(in.name)->lower(*this, in);  // existence checked by translate()
      if (failed()) return std::unexpected(Error{std::string(in.name) + " (" + lower(in.name) + "): " + error_, in.pc});
    }
    const Instruction& last = code_[mb.last];
    if (mb.conditional) {
      if (cond_ == kNoValue) return std::unexpected(Error{std::string(last.name) + ": no branch condition", last.pc});
      emit(Op::CondBr, Type::None, {cond_}, 0, 0);
    } else if (k_.blocks[b].succs.empty()) {
      emit(Op::End, Type::None, {}, 0, 0);
    } else {
      emit(Op::Br, Type::None, {}, 0, 0);
    }
    return {};
  }

  ValueId resolve(ValueId v) {
    while (forward_.size() > v && forward_[v] != kNoValue) {
      const ValueId next = forward_[v];
      if (forward_.size() > next && forward_[next] != kNoValue) forward_[v] = forward_[next];
      v = next;
    }
    return v;
  }

  ValueId read_in(Var v, uint32_t b) {
    const ValueId d = defs_[b][v];
    return d != kNoValue ? resolve(d) : read_recursive(v, b);
  }

  ValueId new_phi(Var v, uint32_t b) {
    const ValueId id = new_inst(Op::Phi, v == kVarScc ? Type::I1 : Type::I32, b);
    k_.insts[id].pc = k_.blocks[b].pc;
    k_.blocks[b].phis.push_back(id);
    phi_var_.resize(k_.insts.size(), 0);
    phi_var_[id] = v;
    return id;
  }

  ValueId read_recursive(Var v, uint32_t b) {
    const std::vector<uint32_t>& preds = k_.blocks[b].preds;
    ValueId val;
    if (!sealed_[b]) {
      val = new_phi(v, b);
      incomplete_[b].push_back(val);
    } else if (preds.empty()) {
      val = undef(v == kVarScc ? Type::I1 : Type::I32);
    } else if (preds.size() == 1) {
      val = read_in(v, preds[0]);
    } else {
      val = new_phi(v, b);
      defs_[b][v] = val;  // breaks cycles through loops
      add_phi_operands(val);
    }
    defs_[b][v] = val;
    return val;
  }

  void add_phi_operands(ValueId phi) {
    const uint32_t b = k_.insts[phi].block;
    for (uint32_t p : k_.blocks[b].preds) {
      const ValueId a = read_in(phi_var_[phi], p);  // may grow k_.insts: no reference is held across it
      k_.insts[phi].args.push_back(a);
    }
  }

  void seal(uint32_t b) {
    for (ValueId phi : incomplete_[b]) add_phi_operands(phi);
    incomplete_[b].clear();
    sealed_[b] = 1;
  }

  // A phi whose operands are all one value (or itself) is that value; repeat until no phi changes, then rewrite
  // every operand. A lane-mask operand makes the phi a lane mask.
  void remove_trivial_phis() {
    forward_.resize(k_.insts.size(), kNoValue);
    for (bool changed = true; changed;) {
      changed = false;
      for (Block& b : k_.blocks) {
        std::erase_if(b.phis, [&](ValueId phi) {
          ValueId same = kNoValue;
          for (ValueId a : k_.insts[phi].args) {
            a = resolve(a);
            if (a == phi || a == same) continue;
            if (same != kNoValue) return false;
            same = a;
          }
          if (same == kNoValue) same = undef(k_.insts[phi].type);
          forward_.resize(k_.insts.size(), kNoValue);
          forward_[phi] = same;
          changed = true;
          return true;
        });
      }
    }
    forward_.resize(k_.insts.size(), kNoValue);
    for (Inst& in : k_.insts) {
      for (ValueId& a : in.args) a = resolve(a);
    }
    for (bool changed = true; changed;) {
      changed = false;
      for (const Block& b : k_.blocks) {
        for (ValueId phi : b.phis) {
          Inst& in = k_.insts[phi];
          if (in.type != Type::I32) continue;
          for (ValueId a : in.args) {
            if (k_.insts[a].type == Type::LaneMask32) {
              in.type = Type::LaneMask32;
              changed = true;
              break;
            }
          }
        }
      }
    }
  }

  Kernel& k_;
  const std::vector<Instruction>& code_;
  std::vector<MachineBlock> mblocks_;
  std::vector<std::vector<ValueId>> defs_;      // [block][var] current definition
  std::vector<uint8_t> sealed_, filled_;
  std::vector<std::vector<ValueId>> incomplete_;  // phis created before their block was sealed
  std::vector<Var> phi_var_;
  std::vector<ValueId> forward_;                // trivial phi -> its value
  std::vector<ValueId> undefs_;                 // inserted at the top of the entry block
  uint32_t cur_ = 0;
  uint64_t pc_ = 0;
  ValueId cond_ = kNoValue;
  std::string error_;
};

}  // namespace

std::expected<Kernel, Error> translate(const code_object::CodeObject& co, const code_object::Kernel& k,
                                       const TranslateOptions& options) {
  auto info = kernel_info(co, k);
  if (!info) return std::unexpected(info.error());
  if (!tables_available()) return std::unexpected(Error{isa::kTablesUnavailable, k.code_vaddr});
  auto code = decode_stream(k.code, k.code_vaddr);
  if (!code) return std::unexpected(Error{"decode: " + code.error().message, code.error().pc});
  if (code->empty()) return std::unexpected(Error{k.name + ": empty kernel", k.code_vaddr});

  // Refusals come first, in program order, so the reported error names the first unsupported instruction.
  for (const Instruction& in : *code) {
    const std::string name = in.name;
    if ((in.flags & isa::inst_flag::IndirectBranch) != 0 || name == "S_SETPC_B64" || name == "S_SWAPPC_B64" ||
        name == "S_GETPC_B64") {
      return std::unexpected(Error{name + " (" + lower(in.name) + "): indirect control flow is not supported", in.pc});
    }
    if (find_semantics(name) == nullptr) {
      return std::unexpected(Error{name + " (" + lower(in.name) + "): no semantics for this opcode", in.pc});
    }
  }
  auto cfg = build_cfg(*code);
  if (!cfg) return std::unexpected(cfg.error());

  Kernel out;
  out.info = std::move(*info);
  Builder b(out, *code, std::move(*cfg));
  if (auto r = b.run(); !r) return std::unexpected(r.error());
  analyze_uniformity(out);
  if (auto v = verify(out); !v) {
    return std::unexpected(Error{"internal: IR verification failed: " + v.error(), k.code_vaddr});
  }
  if (options.optimize) {
    optimize(out);
    if (auto v = verify(out); !v) {
      return std::unexpected(Error{"internal: IR verification failed after optimize: " + v.error(), k.code_vaddr});
    }
  }
  return out;
}

}  // namespace vi::gpu_xlat::ir
