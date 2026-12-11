#pragma once
// IR kernels for the barrier scheduler and the LDS sync points of the HLSL backend (hlsl_emitter.h, "Barriers" and
// "LDS sync points"), shared by test_hlsl_scheduler (emitted text, no device) and test_gpu_barriers (device vs
// interpreter). Built instruction by instruction, so they cover what the corpus never does: whole waves ending before
// the barriers the other waves still run, waves passing different s_barrier instructions, LDS traffic between the
// lanes of one wave with no s_barrier in between, and kernels that never terminate.
//
// Kernarg of every kernel (interp::kKernargPadding bytes): out VA (u64) at 0, `keep` at 8, `iters` at 12, the
// work-group width at 16. Work-groups are 1-D; work-item (group g, local id l) owns out[g * width + l] (two dwords
// per work-item in lds_sync_kernel).
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

namespace vi::gpu_xlat::test {

class IrBuilder {
 public:
  IrBuilder(const char* name, uint32_t lds_bytes) {
    k_.info.name = name;
    k_.info.kernarg_size = 20;
    k_.info.max_flat_workgroup_size = 256;
    k_.info.kernarg_segment_ptr = true;
    k_.info.group_segment_fixed_size = lds_bytes;
  }
  uint32_t block() {
    k_.blocks.emplace_back();
    return static_cast<uint32_t>(k_.blocks.size() - 1);
  }
  void at(uint32_t b) { cur_ = b; }
  ir::ValueId add(ir::Op op, ir::Type t, std::vector<ir::ValueId> args = {}, uint64_t imm = 0, uint32_t aux = 0) {
    const ir::ValueId id = make(op, t, std::move(args), imm, aux, cur_);
    k_.blocks[cur_].body.push_back(id);
    return id;
  }
  // A phi of block b; its operands come from phi_args once every edge exists.
  ir::ValueId phi(uint32_t b, ir::Type t) {
    const ir::ValueId id = make(ir::Op::Phi, t, {}, 0, 0, b);
    k_.blocks[b].phis.push_back(id);
    return id;
  }
  // Operands of `phi` by predecessor block (values that already exist: this adds no instruction).
  void phi_args(ir::ValueId phi, std::vector<std::pair<uint32_t, ir::ValueId>> by_pred) {
    const ir::Block& b = k_.blocks[k_.insts[phi].block];
    std::vector<ir::ValueId> args;
    for (uint32_t p : b.preds) {
      for (const auto& [pred, v] : by_pred) {
        if (pred == p) args.push_back(v);
      }
    }
    k_.insts[phi].args = std::move(args);
  }
  ir::ValueId c32(uint32_t v) { return add(ir::Op::Const, ir::Type::I32, {}, v); }
  ir::ValueId c64(uint64_t v) { return add(ir::Op::Const, ir::Type::I64, {}, v); }
  ir::ValueId input(ir::InputKind kind, uint64_t component, ir::Type t) {
    return add(ir::Op::Input, t, {}, component, static_cast<uint32_t>(kind));
  }
  ir::ValueId icmp(ir::Cmp c, ir::ValueId a, ir::ValueId b) {
    return add(ir::Op::ICmp, ir::Type::I1, {a, b}, 0, static_cast<uint32_t>(c));
  }
  ir::ValueId i32(ir::Op op, ir::ValueId a, ir::ValueId b) { return add(op, ir::Type::I32, {a, b}); }
  void br(uint32_t to) {
    add(ir::Op::Br, ir::Type::None);
    edge(to);
  }
  void cond_br(ir::ValueId cond, uint32_t if_true, uint32_t if_false) {
    add(ir::Op::CondBr, ir::Type::None, {cond});
    edge(if_true);
    edge(if_false);
  }
  void end() { add(ir::Op::End, ir::Type::None); }
  ir::Kernel finish() {
    for (ir::Block& b : k_.blocks) {
      b.pc = b.body.empty() ? 0 : k_.insts[b.body.front()].pc;
      b.end_pc = b.body.empty() ? 0 : k_.insts[b.body.back()].pc + 4;
    }
    ir::analyze_uniformity(k_);
    return std::move(k_);
  }

 private:
  ir::ValueId make(ir::Op op, ir::Type t, std::vector<ir::ValueId> args, uint64_t imm, uint32_t aux, uint32_t b) {
    ir::Inst in;
    in.op = op;
    in.type = t;
    in.args = std::move(args);
    in.imm = imm;
    in.aux = aux;
    in.pc = 4 * k_.insts.size();
    in.block = b;
    k_.insts.push_back(std::move(in));
    return static_cast<ir::ValueId>(k_.insts.size() - 1);
  }
  void edge(uint32_t to) {
    k_.blocks[cur_].succs.push_back(to);
    k_.blocks[to].preds.push_back(cur_);
  }
  ir::Kernel k_;
  uint32_t cur_ = 0;
};

// Launch values every kernel reads in its entry block.
struct Prologue {
  ir::ValueId out, keep, iters, width, lid, group, launch;
};

inline Prologue prologue(IrBuilder& b) {
  using ir::InputKind;
  using ir::Op;
  using ir::Type;
  const ir::ValueId kp = b.add(Op::Pack64, Type::I64, {b.input(InputKind::KernargSegmentPtr, 0, Type::I32),
                                                        b.input(InputKind::KernargSegmentPtr, 1, Type::I32)});
  auto sload = [&](uint64_t offset) {
    return b.add(Op::LoadScalar, Type::I32, {b.add(Op::Add, Type::I64, {kp, b.c64(offset)})}, 0, 4);
  };
  Prologue p;
  p.out = b.add(Op::Pack64, Type::I64, {sload(0), sload(4)});
  p.keep = sload(8);
  p.iters = sload(12);
  p.width = sload(16);
  p.lid = b.input(InputKind::WorkitemId, 0, Type::I32);
  p.group = b.input(InputKind::WorkgroupId, 0, Type::I32);
  p.launch = b.input(InputKind::LaunchExec, 0, Type::LaneMask32);
  return p;
}

// out[(group * width + lid) * per_item + slot] = v under exec.
inline void store_out(IrBuilder& b, const Prologue& p, ir::ValueId v, ir::ValueId exec, uint32_t per_item = 1,
                      uint32_t slot = 0) {
  using ir::Op;
  using ir::Type;
  ir::ValueId item = b.i32(Op::Add, b.i32(Op::Mul, p.group, p.width), p.lid);
  item = b.i32(Op::Add, b.i32(Op::Mul, item, b.c32(per_item)), b.c32(slot));
  const ir::ValueId byte = b.add(Op::ZExt, Type::I64, {b.i32(Op::Shl, item, b.c32(2))});
  b.add(Op::StoreGlobal, Type::None, {b.add(Op::Add, Type::I64, {p.out, byte}), v, exec}, 0, 4);
}

// Waves whose work-items all have local id >= keep end at once - before the s_barriers the other waves run, which
// is valid on RDNA2 (ended waves leave the barrier count). The others write LDS[lid] = group * 1000 + lid, then
// `iters` times read the slot of (lid + 1) % keep - another lane, often another wave - and fold it into their own
// slot, with an s_barrier between every read and write phase. Lanes with lid >= keep in a continuing wave idle.
inline ir::Kernel early_end_kernel() {
  using ir::Cmp;
  using ir::Op;
  using ir::Type;
  IrBuilder b("early_end", 128 * 4);
  const uint32_t entry = b.block(), first = b.block(), loop = b.block(), done = b.block(), exit = b.block();
  b.at(entry);
  const Prologue p = prologue(b);
  const ir::ValueId live = b.add(Op::Ballot, Type::LaneMask32, {b.icmp(Cmp::Ult, p.lid, p.keep), p.launch});
  b.cond_br(b.icmp(Cmp::Eq, live, b.c32(0)), exit, first);

  b.at(first);
  const ir::ValueId addr = b.i32(Op::Shl, p.lid, b.c32(2));
  const ir::ValueId v0 = b.i32(Op::Add, b.i32(Op::Mul, p.group, b.c32(1000)), p.lid);
  b.add(Op::StoreLds, Type::None, {addr, v0, live});
  b.add(Op::Barrier, Type::None);
  const ir::ValueId zero = b.c32(0);
  b.br(loop);

  b.at(loop);
  const ir::ValueId i = b.phi(loop, Type::I32);
  const ir::ValueId acc = b.phi(loop, Type::I32);
  const ir::ValueId next = b.i32(Op::Add, p.lid, b.c32(1));
  const ir::ValueId wrapped = b.add(Op::Select, Type::I32, {b.icmp(Cmp::Eq, next, p.keep), b.c32(0), next});
  const ir::ValueId t = b.add(Op::LoadLds, Type::I32, {b.i32(Op::Shl, wrapped, b.c32(2)), live});
  b.add(Op::Barrier, Type::None);
  const ir::ValueId acc2 = b.i32(Op::Add, b.i32(Op::Xor, b.i32(Op::Mul, acc, b.c32(3)), t), i);
  b.add(Op::StoreLds, Type::None, {addr, acc2, live});
  b.add(Op::Barrier, Type::None);
  const ir::ValueId i2 = b.i32(Op::Add, i, b.c32(1));
  b.cond_br(b.icmp(Cmp::Eq, i2, p.iters), done, loop);
  b.phi_args(i, {{first, zero}, {loop, i2}});
  b.phi_args(acc, {{first, v0}, {loop, acc2}});

  b.at(done);
  store_out(b, p, acc2, live);
  b.br(exit);

  b.at(exit);
  b.end();
  return b.finish();
}

// Wave 0 and the other waves pass different s_barrier instructions (RDNA2 counts any s_barrier); after them every
// work-item reads the LDS slot of local id (lid + 32) % width - the next wave's - and stores it.
inline ir::Kernel split_barrier_kernel() {
  using ir::Cmp;
  using ir::Op;
  using ir::Type;
  IrBuilder b("split_barrier", 128 * 4);
  const uint32_t entry = b.block(), wave0 = b.block(), others = b.block(), join = b.block();
  b.at(entry);
  const Prologue p = prologue(b);
  const ir::ValueId low = b.add(Op::Ballot, Type::LaneMask32, {b.icmp(Cmp::Ult, p.lid, b.c32(32)), p.launch});
  const ir::ValueId addr = b.i32(Op::Shl, p.lid, b.c32(2));
  b.cond_br(b.icmp(Cmp::Ne, low, b.c32(0)), wave0, others);

  b.at(wave0);
  b.add(Op::StoreLds, Type::None, {addr, b.i32(Op::Add, b.i32(Op::Mul, p.lid, b.c32(7)), b.c32(1)), p.launch});
  b.add(Op::Barrier, Type::None);
  b.br(join);

  b.at(others);
  b.add(Op::StoreLds, Type::None, {addr, b.i32(Op::Add, b.i32(Op::Mul, p.lid, b.c32(13)), b.c32(5)), p.launch});
  b.add(Op::Barrier, Type::None);
  b.br(join);

  b.at(join);
  const ir::ValueId up = b.i32(Op::Add, p.lid, b.c32(32));
  const ir::ValueId other =
      b.add(Op::Select, Type::I32, {b.icmp(Cmp::Uge, up, p.width), b.i32(Op::Sub, up, p.width), up});
  const ir::ValueId t = b.add(Op::LoadLds, Type::I32, {b.i32(Op::Shl, other, b.c32(2)), p.launch});
  const ir::ValueId tagged = b.i32(Op::Add, t, b.i32(Op::Mul, p.group, b.c32(100000)));
  store_out(b, p, tagged, p.launch);
  b.end();
  return b.finish();
}

// LDS traffic between lanes of one wave with no s_barrier: write own slot, read lane ^ 1's (read after write),
// overwrite own slot (write after read), read lane ^ 2's; then `iters` rounds of "read lane ^ 1's slot, write own"
// in a loop, whose back edge carries the hazard into the next round. Every slot a lane reads belongs to its own wave,
// so the result does not depend on how waves interleave. Expected sync points: 3 in the entry block, 2 in the loop
// (the hazard of the previous round comes around the back edge) and 1 in the exit block.
inline ir::Kernel lds_sync_kernel() {
  using ir::Cmp;
  using ir::Op;
  using ir::Type;
  IrBuilder b("lds_sync", 128 * 4);
  const uint32_t entry = b.block(), loop = b.block(), done = b.block();
  b.at(entry);
  const Prologue p = prologue(b);
  const ir::ValueId addr = b.i32(Op::Shl, p.lid, b.c32(2));
  auto slot_of = [&](uint32_t x) { return b.i32(Op::Shl, b.i32(Op::Xor, p.lid, b.c32(x)), b.c32(2)); };
  const ir::ValueId v0 = b.i32(Op::Add, b.i32(Op::Mul, p.group, b.c32(977)), b.i32(Op::Mul, p.lid, b.c32(31)));
  b.add(Op::StoreLds, Type::None, {addr, v0, p.launch});
  const ir::ValueId t1 = b.add(Op::LoadLds, Type::I32, {slot_of(1), p.launch});
  b.add(Op::StoreLds, Type::None, {addr, b.i32(Op::Add, t1, b.c32(100)), p.launch});
  const ir::ValueId t2 = b.add(Op::LoadLds, Type::I32, {slot_of(2), p.launch});
  store_out(b, p, t1, p.launch, 3, 0);
  store_out(b, p, t2, p.launch, 3, 1);
  const ir::ValueId zero = b.c32(0);
  b.br(loop);

  b.at(loop);
  const ir::ValueId i = b.phi(loop, Type::I32);
  const ir::ValueId t = b.add(Op::LoadLds, Type::I32, {slot_of(1), p.launch});
  b.add(Op::StoreLds, Type::None, {addr, b.i32(Op::Add, b.i32(Op::Mul, t, b.c32(3)), i), p.launch});
  const ir::ValueId i2 = b.i32(Op::Add, i, b.c32(1));
  b.cond_br(b.icmp(Cmp::Uge, i2, p.iters), done, loop);
  b.phi_args(i, {{entry, zero}, {loop, i2}});

  b.at(done);
  store_out(b, p, b.add(Op::LoadLds, Type::I32, {addr, p.launch}), p.launch, 3, 2);
  b.end();
  return b.finish();
}

// Never terminates: every wave loops over an s_barrier forever. The step limit must end it with a fault.
inline ir::Kernel barrier_spin_kernel() {
  IrBuilder b("barrier_spin", 0);
  const uint32_t entry = b.block(), loop = b.block();
  b.at(entry);
  b.br(loop);
  b.at(loop);
  b.add(ir::Op::Barrier, ir::Type::None);
  b.br(loop);
  return b.finish();
}

// Never terminates: wave 0 spins without a barrier while the other waves wait at an s_barrier. The step limit ends
// wave 0 with a fault; the waiting waves are then released and store 1.
inline ir::Kernel wave_spin_kernel() {
  using ir::Cmp;
  using ir::Op;
  using ir::Type;
  IrBuilder b("wave_spin", 0);
  const uint32_t entry = b.block(), spin = b.block(), wait = b.block();
  b.at(entry);
  const Prologue p = prologue(b);
  const ir::ValueId low = b.add(Op::Ballot, Type::LaneMask32, {b.icmp(Cmp::Ult, p.lid, b.c32(32)), p.launch});
  b.cond_br(b.icmp(Cmp::Ne, low, b.c32(0)), spin, wait);
  b.at(spin);
  b.br(spin);
  b.at(wait);
  b.add(Op::Barrier, Type::None);
  store_out(b, p, b.c32(1), p.launch);
  b.end();
  return b.finish();
}

inline std::vector<uint8_t> sync_kernarg(uint64_t out_va, uint32_t keep, uint32_t iters, uint32_t width) {
  std::vector<uint8_t> k(interp::kKernargPadding, 0);
  std::memcpy(k.data(), &out_va, 8);
  std::memcpy(k.data() + 8, &keep, 4);
  std::memcpy(k.data() + 12, &iters, 4);
  std::memcpy(k.data() + 16, &width, 4);
  return k;
}

}  // namespace vi::gpu_xlat::test
