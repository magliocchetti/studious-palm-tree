// IR passes: uniformity analysis, constant propagation with a few peepholes, readfirstlane removal on uniform values,
// dead-code elimination. None of them changes the CFG (the backend's PC dispatcher mirrors the machine blocks).
#include <algorithm>
#include <array>
#include <vector>

#include "eval.h"
#include "vi/gpu_xlat/ir.h"

namespace vi::gpu_xlat::ir {

namespace {

enum class Fixed : uint8_t { No, Uniform, Divergent };

// Uniformity that does not depend on the operands.
Fixed intrinsic_uniformity(const Inst& in) {
  switch (in.op) {
    case Op::Undef:
    case Op::Const:
    case Op::Ballot:         // the same mask in every lane
    case Op::ReadFirstLane:
    case Op::LoadScalar:     // uniform address, one load for the wave
      return Fixed::Uniform;
    case Op::Input:
      return static_cast<InputKind>(in.aux) == InputKind::WorkitemId ? Fixed::Divergent : Fixed::Uniform;
    case Op::LaneBit:
    case Op::Bpermute:
    case Op::Predicate:      // inactive lanes keep their old values
    case Op::LoadGlobal:
    case Op::AtomicAddGlobal:
    case Op::LoadLds:
      return Fixed::Divergent;
    default:
      return in.type == Type::None ? Fixed::Uniform : Fixed::No;
  }
}

template <class F>
void for_each_live(Kernel& k, F&& f) {
  for (Block& b : k.blocks) {
    for (ValueId id : b.phis) f(id);
    for (ValueId id : b.body) f(id);
  }
}

}  // namespace

void analyze_uniformity(Kernel& k) {
  // Optimistic: everything not intrinsically divergent starts uniform; divergence then spreads through operands until
  // a fixpoint. Branches are wave-uniform by construction, so a phi of uniform values is uniform.
  for_each_live(k, [&](ValueId id) {
    Inst& in = k.insts[id];
    in.uniformity = intrinsic_uniformity(in) == Fixed::Divergent ? Uniformity::Divergent : Uniformity::Uniform;
  });
  for (bool changed = true; changed;) {
    changed = false;
    for_each_live(k, [&](ValueId id) {
      Inst& in = k.insts[id];
      if (in.uniformity == Uniformity::Divergent || intrinsic_uniformity(in) != Fixed::No) return;
      for (ValueId a : in.args) {
        if (k.insts[a].uniformity == Uniformity::Divergent) {
          in.uniformity = Uniformity::Divergent;
          changed = true;
          return;
        }
      }
    });
  }
}

namespace {

bool is_const(const Kernel& k, ValueId v, uint64_t* value = nullptr) {
  if (k.insts[v].op != Op::Const) return false;
  if (value != nullptr) *value = k.insts[v].imm;
  return true;
}

// Replacement for `id`, kNoValue when it stays; folds constants in place.
ValueId simplify(Kernel& k, ValueId id) {
  Inst& in = k.insts[id];
  const std::vector<ValueId>& a = in.args;
  switch (in.op) {
    case Op::Phi: {
      ValueId same = kNoValue;
      for (ValueId x : a) {
        if (x == id || x == same) continue;
        if (same != kNoValue) return kNoValue;
        same = x;
      }
      return same;
    }
    case Op::Select: {
      uint64_t c;
      if (is_const(k, a[0], &c)) return (c & 1) != 0 ? a[1] : a[2];
      return a[1] == a[2] ? a[1] : kNoValue;
    }
    case Op::Predicate: {
      uint64_t e;
      if (a[1] == a[2] || k.insts[a[2]].op == Op::Undef) return a[1];  // inactive lanes were undefined anyway
      if (is_const(k, a[0], &e)) {
        if ((e & 0xFFFFFFFFu) == 0xFFFFFFFFu) return a[1];
        if ((e & 0xFFFFFFFFu) == 0) return a[2];
      }
      return kNoValue;
    }
    case Op::Trunc:
    case Op::Hi32:
      if (k.insts[a[0]].op == Op::Pack64) return k.insts[a[0]].args[in.op == Op::Trunc ? 0 : 1];
      break;
    case Op::Bitcast: {
      // f32 -> bits -> f32 (or bits -> f32 -> bits) round trips; binary16 round trips drop bits 31:16.
      const Inst& inner = k.insts[a[0]];
      if (inner.op == Op::Bitcast && in.type != Type::F16 && inner.type != Type::F16 &&
          k.insts[inner.args[0]].type != Type::F16) {
        return inner.args[0];
      }
      break;
    }
    case Op::ReadFirstLane:
      if (k.insts[a[0]].uniformity == Uniformity::Uniform) return a[0];
      break;
    default:
      break;
  }
  if (!is_foldable(in.op) || a.empty() || a.size() > 3) return kNoValue;
  std::array<uint64_t, 3> v{};
  for (size_t i = 0; i < a.size(); ++i) {
    if (!is_const(k, a[i], &v[i])) return kNoValue;
  }
  const uint64_t r = eval_int(in.op, in.type, in.aux, v.data(), k.insts[a[0]].type);
  in.op = Op::Const;
  in.imm = r;
  in.aux = 0;
  in.args.clear();
  in.uniformity = Uniformity::Uniform;
  return kNoValue;
}

void dead_code_elimination(Kernel& k) {
  std::vector<uint8_t> live(k.insts.size(), 0);
  std::vector<ValueId> work;
  for_each_live(k, [&](ValueId id) {
    if (has_side_effects(k.insts[id].op)) {
      live[id] = 1;
      work.push_back(id);
    }
  });
  while (!work.empty()) {
    const ValueId id = work.back();
    work.pop_back();
    for (ValueId a : k.insts[id].args) {
      if (!live[a]) {
        live[a] = 1;
        work.push_back(a);
      }
    }
  }
  for (Block& b : k.blocks) {
    std::erase_if(b.phis, [&](ValueId id) { return !live[id]; });
    std::erase_if(b.body, [&](ValueId id) { return !live[id]; });
  }
}

}  // namespace

void optimize(Kernel& k) {
  std::vector<ValueId> forward(k.insts.size(), kNoValue);
  auto resolve = [&](ValueId v) {
    while (forward[v] != kNoValue) v = forward[v];
    return v;
  };
  for (bool changed = true; changed;) {
    changed = false;
    analyze_uniformity(k);
    for (Block& b : k.blocks) {
      auto step = [&](ValueId id) {
        for (ValueId& x : k.insts[id].args) x = resolve(x);
        const ValueId r = simplify(k, id);
        if (r == kNoValue || r == id) return false;
        forward[id] = resolve(r);
        changed = true;
        return true;
      };
      std::erase_if(b.phis, step);
      std::erase_if(b.body, step);
    }
    for_each_live(k, [&](ValueId id) {
      for (ValueId& x : k.insts[id].args) x = resolve(x);
    });
  }
  dead_code_elimination(k);
  analyze_uniformity(k);
}

}  // namespace vi::gpu_xlat::ir
