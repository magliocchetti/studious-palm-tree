// IR utilities: launch facts from the kernel descriptor, names, printing and the structural verifier.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "vi/gpu_xlat/ir.h"

namespace vi::gpu_xlat::ir {

namespace {

uint32_t bits(uint32_t v, unsigned lo, unsigned n) { return (v >> lo) & ((1u << n) - 1u); }

std::unexpected<Error> fail(uint64_t pc, std::string msg) { return std::unexpected(Error{std::move(msg), pc}); }

}  // namespace

std::expected<KernelInfo, Error> kernel_info(const code_object::CodeObject& co, const code_object::Kernel& k) {
  const code_object::KernelDescriptor& kd = k.kd;
  const uint64_t pc = k.code_vaddr;
  KernelInfo info;
  info.name = k.name;
  info.code_pc = pc;
  info.group_segment_fixed_size = kd.group_segment_fixed_size;
  info.private_segment_fixed_size = kd.private_segment_fixed_size;
  info.kernarg_size = kd.kernarg_size;

  if (!kd.enable_wavefront_size32) return fail(pc, k.name + ": wave64 kernels are not supported (wave32 only)");
  // COMPUTE_PGM_RSRC2 (AMDGPUUsage.rst@llvmorg-23.1.7, compute_pgm_rsrc2 for GFX6-GFX12).
  const uint32_t r2 = kd.compute_pgm_rsrc2;
  if (kd.uses_dynamic_stack || kd.private_segment_fixed_size != 0 || bits(r2, 0, 1) != 0) {
    return fail(pc, k.name + ": scratch (private segment) is not supported");
  }
  struct Unsupported {
    bool on;
    const char* what;
  };
  for (const Unsupported& u : {Unsupported{kd.enable_sgpr_dispatch_ptr, "dispatch pointer"},
                               Unsupported{kd.enable_sgpr_queue_ptr, "queue pointer"},
                               Unsupported{kd.enable_sgpr_dispatch_id, "dispatch id"},
                               Unsupported{kd.enable_sgpr_flat_scratch_init, "flat scratch init"},
                               Unsupported{kd.enable_sgpr_private_segment_size, "private segment size"},
                               Unsupported{bits(r2, 10, 1) != 0, "work-group info"}}) {
    if (u.on) return fail(pc, k.name + ": the " + u.what + " SGPR is not supported");
  }
  info.private_segment_buffer = kd.enable_sgpr_private_segment_buffer;
  info.kernarg_segment_ptr = kd.enable_sgpr_kernarg_segment_ptr;
  info.user_sgpr_count = bits(r2, 1, 5);
  const uint32_t enabled_user = (info.private_segment_buffer ? 4u : 0u) + (info.kernarg_segment_ptr ? 2u : 0u);
  if (info.user_sgpr_count != enabled_user) {
    // Preloaded kernel arguments or unknown user data would sit between the enabled fields and the system SGPRs.
    return fail(pc, k.name + ": USER_SGPR_COUNT " + std::to_string(info.user_sgpr_count) +
                        " does not match the enabled user SGPRs (" + std::to_string(enabled_user) + ")");
  }
  info.workgroup_id = {bits(r2, 7, 1) != 0, bits(r2, 8, 1) != 0, bits(r2, 9, 1) != 0};
  const uint32_t ids = bits(r2, 11, 2);
  if (ids == 3) return fail(pc, k.name + ": ENABLE_VGPR_WORKITEM_ID 3 is undefined");
  info.workitem_id_dims = ids + 1;

  // COMPUTE_PGM_RSRC1: FLOAT_ROUND_MODE_32 13:12, FLOAT_ROUND_MODE_16_64 15:14 (0 = nearest even),
  // FLOAT_DENORM_MODE_32 17:16, FLOAT_DENORM_MODE_16_64 19:18, ENABLE_DX10_CLAMP 21, ENABLE_IEEE_MODE 23.
  const uint32_t r1 = kd.compute_pgm_rsrc1;
  if (bits(r1, 12, 4) != 0) return fail(pc, k.name + ": only round-to-nearest-even float modes are supported");
  info.denorm_mode_32 = static_cast<uint8_t>(bits(r1, 16, 2));
  info.denorm_mode_16_64 = static_cast<uint8_t>(bits(r1, 18, 2));
  info.dx10_clamp = bits(r1, 21, 1) != 0;
  info.ieee_mode = bits(r1, 23, 1) != 0;

  auto meta = code_object::kernel_metadata(co);
  if (!meta) return fail(pc, k.name + ": metadata: " + meta.error().message);
  const auto it = std::find_if(meta->begin(), meta->end(), [&](const auto& m) { return m.name == k.name; });
  if (it == meta->end()) return fail(pc, k.name + ": no NT_AMDGPU_METADATA entry for the kernel");
  if (it->wavefront_size != 32) return fail(pc, k.name + ": metadata .wavefront_size is not 32");
  info.sgpr_count = static_cast<uint32_t>(it->sgpr_count);
  info.vgpr_count = static_cast<uint32_t>(it->vgpr_count);
  info.max_flat_workgroup_size = static_cast<uint32_t>(it->max_flat_workgroup_size);
  for (const auto& a : it->args) {
    if (a.offset > info.kernarg_size || a.size > info.kernarg_size - a.offset) {
      return fail(pc, k.name + ": metadata argument '" + a.name + "' lies outside KERNARG_SIZE");
    }
    info.args.push_back({a.name, a.value_kind, static_cast<uint32_t>(a.offset), static_cast<uint32_t>(a.size)});
  }
  return info;
}

const char* op_name(Op op) {
  switch (op) {
    case Op::Undef: return "undef";
    case Op::Const: return "const";
    case Op::Input: return "input";
    case Op::Phi: return "phi";
    case Op::Add: return "add";
    case Op::Sub: return "sub";
    case Op::Mul: return "mul";
    case Op::MulHiU: return "mulhi.u";
    case Op::MulHiS: return "mulhi.s";
    case Op::And: return "and";
    case Op::Or: return "or";
    case Op::Xor: return "xor";
    case Op::Not: return "not";
    case Op::Shl: return "shl";
    case Op::LShr: return "lshr";
    case Op::AShr: return "ashr";
    case Op::UMin: return "umin";
    case Op::UMax: return "umax";
    case Op::SMin: return "smin";
    case Op::SMax: return "smax";
    case Op::BfeU: return "bfe.u";
    case Op::BfeS: return "bfe.s";
    case Op::ICmp: return "icmp";
    case Op::Select: return "select";
    case Op::ZExt: return "zext";
    case Op::SExt: return "sext";
    case Op::Trunc: return "trunc";
    case Op::Hi32: return "hi32";
    case Op::Pack64: return "pack64";
    case Op::Bitcast: return "bitcast";
    case Op::FAdd: return "fadd";
    case Op::FSub: return "fsub";
    case Op::FMul: return "fmul";
    case Op::Fma: return "fma";
    case Op::FMin: return "fmin";
    case Op::FMax: return "fmax";
    case Op::FFloor: return "ffloor";
    case Op::FNeg: return "fneg";
    case Op::FAbs: return "fabs";
    case Op::CvtF32ToF16: return "cvt.f16.f32";
    case Op::CvtF16ToF32: return "cvt.f32.f16";
    case Op::CvtU32ToF32: return "cvt.f32.u32";
    case Op::LaneBit: return "lanebit";
    case Op::Ballot: return "ballot";
    case Op::ReadFirstLane: return "readfirstlane";
    case Op::Bpermute: return "bpermute";
    case Op::Predicate: return "predicate";
    case Op::LoadScalar: return "load.scalar";
    case Op::LoadGlobal: return "load.global";
    case Op::StoreGlobal: return "store.global";
    case Op::AtomicAddGlobal: return "atomic.add.global";
    case Op::LoadLds: return "load.lds";
    case Op::StoreLds: return "store.lds";
    case Op::Barrier: return "barrier";
    case Op::Br: return "br";
    case Op::CondBr: return "condbr";
    case Op::End: return "end";
  }
  return "?";
}

const char* type_name(Type t) {
  switch (t) {
    case Type::None: return "none";
    case Type::I1: return "i1";
    case Type::I32: return "i32";
    case Type::I64: return "i64";
    case Type::F32: return "f32";
    case Type::F16: return "f16";
    case Type::LaneMask32: return "lanemask32";
  }
  return "?";
}

bool is_terminator(Op op) { return op == Op::Br || op == Op::CondBr || op == Op::End; }

bool has_side_effects(Op op) {
  switch (op) {
    case Op::LoadGlobal:  // may fault: kept so an out-of-bounds access is never optimised away
    case Op::StoreGlobal:
    case Op::AtomicAddGlobal:
    case Op::LoadLds:
    case Op::StoreLds:
    case Op::Barrier:
      return true;
    default:
      return is_terminator(op);
  }
}

namespace {

const char* cmp_name(uint32_t c) {
  static const char* const names[] = {"eq", "ne", "ult", "ule", "ugt", "uge", "slt", "sle", "sgt", "sge"};
  return c < std::size(names) ? names[c] : "?";
}

const char* input_name(uint32_t kind) {
  switch (static_cast<InputKind>(kind)) {
    case InputKind::PrivateSegmentBuffer: return "private_segment_buffer";
    case InputKind::KernargSegmentPtr: return "kernarg_segment_ptr";
    case InputKind::WorkgroupId: return "workgroup_id";
    case InputKind::WorkitemId: return "workitem_id";
    case InputKind::LaunchExec: return "launch_exec";
  }
  return "?";
}

void append(std::string& s, const char* fmt, auto... args) {
  char buf[160];
  std::snprintf(buf, sizeof buf, fmt, args...);
  s += buf;
}

void print_inst(std::string& s, const Kernel& k, ValueId id) {
  const Inst& in = k.insts[id];
  s += "  ";
  if (in.type != Type::None) {
    append(s, "%%%u:%s%s = ", id, type_name(in.type), in.uniformity == Uniformity::Uniform ? " u" : "");
  }
  s += op_name(in.op);
  switch (in.op) {
    case Op::Const: append(s, " 0x%llx", static_cast<unsigned long long>(in.imm)); break;
    case Op::Input: append(s, " %s.%llu", input_name(in.aux), static_cast<unsigned long long>(in.imm)); break;
    case Op::ICmp: append(s, ".%s", cmp_name(in.aux)); break;
    case Op::LoadScalar:
    case Op::LoadGlobal:
    case Op::StoreGlobal:
    case Op::AtomicAddGlobal:
    case Op::LoadLds:
    case Op::StoreLds: append(s, ".b%u", in.aux * 8); break;
    default: break;
  }
  for (size_t i = 0; i < in.args.size(); ++i) append(s, "%s %%%u", i == 0 ? "" : ",", in.args[i]);
  const Block& b = k.blocks[in.block];
  if (in.op == Op::Br || in.op == Op::CondBr) {
    for (uint32_t succ : b.succs) append(s, " bb%u", succ);
  }
  append(s, "    ; 0x%llx\n", static_cast<unsigned long long>(in.pc));
}

}  // namespace

std::string print(const Kernel& k) {
  const KernelInfo& i = k.info;
  std::string s;
  append(s, "kernel %s wave%u sgprs=%u vgprs=%u lds=%u kernarg=%u denorm32=%u denorm16_64=%u ieee=%u\n",
         i.name.c_str(), i.wave_size, i.sgpr_count, i.vgpr_count, i.group_segment_fixed_size, i.kernarg_size,
         unsigned{i.denorm_mode_32}, unsigned{i.denorm_mode_16_64}, unsigned{i.ieee_mode});
  for (uint32_t bi = 0; bi < k.blocks.size(); ++bi) {
    const Block& b = k.blocks[bi];
    append(s, "bb%u [0x%llx, 0x%llx) preds:", bi, static_cast<unsigned long long>(b.pc),
           static_cast<unsigned long long>(b.end_pc));
    for (uint32_t p : b.preds) append(s, " bb%u", p);
    s += "\n";
    for (ValueId id : b.phis) print_inst(s, k, id);
    for (ValueId id : b.body) print_inst(s, k, id);
  }
  return s;
}

// ---- verifier

namespace {

bool is32(Type t) { return t == Type::I32 || t == Type::LaneMask32; }
bool is_int(Type t) { return is32(t) || t == Type::I64 || t == Type::I1; }
bool is_float(Type t) { return t == Type::F32 || t == Type::F16; }

// Operand arity and type rules of ir.h's Op comments. Returns an empty string when the instruction is well-typed.
std::string check_types(const Kernel& k, const Inst& in) {
  auto t = [&](size_t i) { return k.insts[in.args[i]].type; };
  auto arity = [&](size_t n) { return in.args.size() == n ? std::string() : std::string("wrong operand count"); };
  auto same_int = [&](size_t n) -> std::string {
    if (in.args.size() != n) return "wrong operand count";
    for (size_t i = 0; i < n; ++i) {
      if (!(t(i) == in.type || (is32(t(i)) && is32(in.type)))) return "operand type differs from the result";
    }
    return is_int(in.type) ? std::string() : std::string("integer op with a non-integer type");
  };
  switch (in.op) {
    case Op::Undef:
    case Op::Const:
    case Op::Input: return arity(0);
    case Op::Phi:
      for (size_t i = 0; i < in.args.size(); ++i) {
        if (!(t(i) == in.type || (is32(t(i)) && is32(in.type)))) return "phi operand type differs from the phi";
      }
      return in.type != Type::None ? std::string() : std::string("phi without a type");
    case Op::Add: case Op::Sub: case Op::Mul: case Op::And: case Op::Or: case Op::Xor:
    case Op::UMin: case Op::UMax: case Op::SMin: case Op::SMax: return same_int(2);
    case Op::MulHiU: case Op::MulHiS: return in.type == Type::I32 ? same_int(2) : "mulhi is I32 only";
    case Op::Not: return same_int(1);
    case Op::Shl: case Op::LShr: case Op::AShr:
      if (in.args.size() != 2) return "wrong operand count";
      if (!(t(0) == in.type || (is32(t(0)) && is32(in.type))) || !is32(t(1))) return "shift operand types";
      return {};
    case Op::BfeU: case Op::BfeS: return in.type == Type::I32 ? same_int(3) : "bfe is I32 only";
    case Op::ICmp:
      if (in.args.size() != 2 || in.type != Type::I1) return "icmp shape";
      return (t(0) == t(1) || (is32(t(0)) && is32(t(1)))) && is_int(t(0)) ? std::string() : "icmp operand types";
    case Op::Select:
      if (in.args.size() != 3 || t(0) != Type::I1) return "select shape";
      return (t(1) == in.type || (is32(t(1)) && is32(in.type))) && (t(2) == in.type || (is32(t(2)) && is32(in.type)))
                 ? std::string()
                 : "select operand types";
    case Op::ZExt: case Op::SExt:
      return in.args.size() == 1 && (t(0) == Type::I1 || is32(t(0))) && (in.type == Type::I32 || in.type == Type::I64)
                 ? std::string()
                 : "extension shape";
    case Op::Trunc: case Op::Hi32:
      return in.args.size() == 1 && t(0) == Type::I64 && in.type == Type::I32 ? std::string() : "trunc/hi32 shape";
    case Op::Pack64:
      return in.args.size() == 2 && is32(t(0)) && is32(t(1)) && in.type == Type::I64 ? std::string() : "pack64 shape";
    case Op::Bitcast: {
      if (in.args.size() != 1) return "wrong operand count";
      const Type a = t(0);
      const bool ok = (is32(a) && (in.type == Type::F32 || in.type == Type::F16)) ||
                      ((a == Type::F32 || a == Type::F16) && is32(in.type));
      return ok ? std::string() : "bitcast types";
    }
    case Op::FAdd: case Op::FSub: case Op::FMul: case Op::FMin: case Op::FMax:
    case Op::Fma: case Op::FFloor: case Op::FNeg: case Op::FAbs: {
      const size_t n = in.op == Op::Fma ? 3 : (in.op == Op::FFloor || in.op == Op::FNeg || in.op == Op::FAbs) ? 1 : 2;
      if (in.args.size() != n || !is_float(in.type)) return "float op shape";
      if (in.type == Type::F16 && in.op != Op::FMul && in.op != Op::FNeg && in.op != Op::FAbs) {
        return "binary16 arithmetic other than fmul is not modelled";
      }
      for (size_t i = 0; i < n; ++i) {
        if (t(i) != in.type) return "float operand type differs from the result";
      }
      return {};
    }
    case Op::CvtF32ToF16: return in.args.size() == 1 && t(0) == Type::F32 && in.type == Type::F16 ? "" : "cvt shape";
    case Op::CvtF16ToF32: return in.args.size() == 1 && t(0) == Type::F16 && in.type == Type::F32 ? "" : "cvt shape";
    case Op::CvtU32ToF32: return in.args.size() == 1 && is32(t(0)) && in.type == Type::F32 ? "" : "cvt shape";
    case Op::LaneBit: return in.args.size() == 1 && is32(t(0)) && in.type == Type::I1 ? "" : "lanebit shape";
    case Op::Ballot:
      return in.args.size() == 2 && t(0) == Type::I1 && is32(t(1)) && in.type == Type::LaneMask32 ? "" : "ballot shape";
    case Op::ReadFirstLane:
      return in.args.size() == 2 && is32(t(0)) && is32(t(1)) && is32(in.type) ? "" : "readfirstlane shape";
    case Op::Bpermute:
      return in.args.size() == 3 && is32(t(0)) && is32(t(1)) && is32(t(2)) && in.type == Type::I32 ? ""
                                                                                                   : "bpermute shape";
    case Op::Predicate:
      if (in.args.size() != 3 || !is32(t(0))) return "predicate shape";
      return (t(1) == in.type || (is32(t(1)) && is32(in.type))) && (t(2) == in.type || (is32(t(2)) && is32(in.type)))
                 ? std::string()
                 : "predicate operand types";
    case Op::LoadScalar: return in.args.size() == 1 && t(0) == Type::I64 && in.type == Type::I32 ? "" : "load shape";
    case Op::LoadGlobal:
      return in.args.size() == 2 && t(0) == Type::I64 && is32(t(1)) && in.type == Type::I32 ? "" : "load shape";
    case Op::StoreGlobal:
      return in.args.size() == 3 && t(0) == Type::I64 && is32(t(1)) && is32(t(2)) && in.type == Type::None
                 ? ""
                 : "store shape";
    case Op::AtomicAddGlobal:
      return in.args.size() == 3 && t(0) == Type::I64 && is32(t(1)) && is32(t(2)) && in.type == Type::I32
                 ? ""
                 : "atomic shape";
    case Op::LoadLds:
      return in.args.size() == 2 && is32(t(0)) && is32(t(1)) && in.type == Type::I32 ? "" : "lds load shape";
    case Op::StoreLds:
      return in.args.size() == 3 && is32(t(0)) && is32(t(1)) && is32(t(2)) && in.type == Type::None ? ""
                                                                                                     : "lds store shape";
    case Op::Barrier:
    case Op::Br:
    case Op::End: return arity(0);
    case Op::CondBr: return in.args.size() == 1 && t(0) == Type::I1 ? "" : "condbr shape";
  }
  return "unknown op";
}

// Immediate dominators (Cooper, Harvey and Kennedy, "A Simple, Fast Dominance Algorithm", 2001).
std::vector<uint32_t> dominators(const Kernel& k, std::vector<uint32_t>& rpo_index) {
  const uint32_t n = static_cast<uint32_t>(k.blocks.size());
  constexpr uint32_t kNone = ~0u;
  std::vector<uint32_t> order;
  std::vector<uint8_t> seen(n, 0);
  std::vector<std::pair<uint32_t, size_t>> stack{{k.entry, 0}};
  seen[k.entry] = 1;
  while (!stack.empty()) {
    auto& [b, next] = stack.back();
    if (next < k.blocks[b].succs.size()) {
      const uint32_t s = k.blocks[b].succs[next++];
      if (!seen[s]) {
        seen[s] = 1;
        stack.push_back({s, 0});
      }
    } else {
      order.push_back(b);
      stack.pop_back();
    }
  }
  std::reverse(order.begin(), order.end());
  rpo_index.assign(n, kNone);
  for (uint32_t i = 0; i < order.size(); ++i) rpo_index[order[i]] = i;
  std::vector<uint32_t> idom(n, kNone);
  idom[k.entry] = k.entry;
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t b : order) {
      if (b == k.entry) continue;
      uint32_t nd = kNone;
      for (uint32_t p : k.blocks[b].preds) {
        if (idom[p] == kNone) continue;
        if (nd == kNone) {
          nd = p;
          continue;
        }
        uint32_t x = p, y = nd;
        while (x != y) {
          while (rpo_index[x] > rpo_index[y]) x = idom[x];
          while (rpo_index[y] > rpo_index[x]) y = idom[y];
        }
        nd = x;
      }
      if (nd != idom[b]) {
        idom[b] = nd;
        changed = true;
      }
    }
  }
  return idom;
}

}  // namespace

std::expected<void, std::string> verify(const Kernel& k) {
  const uint32_t nb = static_cast<uint32_t>(k.blocks.size());
  const size_t ni = k.insts.size();
  if (nb == 0 || k.entry >= nb) return std::unexpected(std::string("no entry block"));
  if (!k.blocks[k.entry].preds.empty()) return std::unexpected(std::string("the entry block has predecessors"));
  auto where = [&](ValueId id) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%%%u (pc 0x%llx)", id, static_cast<unsigned long long>(k.insts[id].pc));
    return std::string(buf);
  };

  // Position of every live instruction: block and index (phis come before index 0 of the body).
  constexpr uint32_t kNone = ~0u;
  std::vector<uint32_t> def_block(ni, kNone);
  std::vector<int64_t> def_pos(ni, 0);
  for (uint32_t bi = 0; bi < nb; ++bi) {
    const Block& b = k.blocks[bi];
    for (uint32_t s : b.succs) {
      if (s >= nb) return std::unexpected("bb" + std::to_string(bi) + ": successor out of range");
      const auto& sp = k.blocks[s].preds;
      if (std::find(sp.begin(), sp.end(), bi) == sp.end()) {
        return std::unexpected("bb" + std::to_string(bi) + " -> bb" + std::to_string(s) + " missing from preds");
      }
    }
    for (uint32_t p : b.preds) {
      if (p >= nb) return std::unexpected("bb" + std::to_string(bi) + ": predecessor out of range");
      const auto& ps = k.blocks[p].succs;
      if (std::find(ps.begin(), ps.end(), bi) == ps.end()) {
        return std::unexpected("bb" + std::to_string(bi) + " has pred bb" + std::to_string(p) + " without the edge");
      }
    }
    if (b.body.empty() || !is_terminator(k.insts[b.body.back()].op)) {
      return std::unexpected("bb" + std::to_string(bi) + " does not end with a terminator");
    }
    const Op term = k.insts[b.body.back()].op;
    const size_t want_succs = term == Op::End ? 0 : term == Op::Br ? 1 : 2;
    if (b.succs.size() != want_succs) return std::unexpected("bb" + std::to_string(bi) + ": successor count");
    for (size_t i = 0; i < b.phis.size(); ++i) {
      const ValueId id = b.phis[i];
      if (id >= ni || def_block[id] != kNone) return std::unexpected("bad or repeated phi id in bb" + std::to_string(bi));
      if (k.insts[id].op != Op::Phi) return std::unexpected(where(id) + ": non-phi in the phi list");
      def_block[id] = bi;
      def_pos[id] = -1;
    }
    for (size_t i = 0; i < b.body.size(); ++i) {
      const ValueId id = b.body[i];
      if (id >= ni || def_block[id] != kNone) return std::unexpected("bad or repeated id in bb" + std::to_string(bi));
      const Op op = k.insts[id].op;
      if (op == Op::Phi) return std::unexpected(where(id) + ": phi in a block body");
      if (is_terminator(op) != (i + 1 == b.body.size())) return std::unexpected(where(id) + ": misplaced terminator");
      def_block[id] = bi;
      def_pos[id] = static_cast<int64_t>(i);
    }
  }

  std::vector<uint32_t> rpo_index;
  const std::vector<uint32_t> idom = dominators(k, rpo_index);
  auto dominates = [&](uint32_t a, uint32_t b) {
    if (idom[b] == kNone) return true;  // unreachable use: vacuous
    for (uint32_t x = b;; x = idom[x]) {
      if (x == a) return true;
      if (x == k.entry) return false;
    }
  };

  for (uint32_t bi = 0; bi < nb; ++bi) {
    const Block& b = k.blocks[bi];
    auto check = [&](ValueId id, int64_t pos) -> std::expected<void, std::string> {
      const Inst& in = k.insts[id];
      if (in.block != bi) return std::unexpected(where(id) + ": Inst::block is stale");
      for (const ValueId a : in.args) {  // before check_types, which reads the operands' types
        if (a >= ni || def_block[a] == kNone) return std::unexpected(where(id) + ": operand is not a live value");
        if (k.insts[a].type == Type::None) return std::unexpected(where(id) + ": operand has no value");
      }
      if (const std::string e = check_types(k, in); !e.empty()) {
        return std::unexpected(where(id) + " " + op_name(in.op) + ": " + e);
      }
      for (size_t ai = 0; ai < in.args.size(); ++ai) {
        const ValueId a = in.args[ai];
        if (in.op == Op::Phi) {
          if (!dominates(def_block[a], b.preds[ai])) {
            return std::unexpected(where(id) + ": phi operand does not dominate its predecessor");
          }
        } else if (def_block[a] == bi ? def_pos[a] >= pos : !dominates(def_block[a], bi)) {
          return std::unexpected(where(id) + ": operand " + where(a) + " does not dominate its use");
        }
      }
      return {};
    };
    for (ValueId id : b.phis) {
      if (k.insts[id].args.size() != b.preds.size()) return std::unexpected(where(id) + ": phi arity != preds");
      if (auto r = check(id, -1); !r) return r;
    }
    for (size_t i = 0; i < b.body.size(); ++i) {
      if (auto r = check(b.body[i], static_cast<int64_t>(i)); !r) return r;
    }
  }
  return {};
}

}  // namespace vi::gpu_xlat::ir
