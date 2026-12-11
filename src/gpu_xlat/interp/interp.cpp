// Wave32 interpreter over the B2 IR. Values live in one 32-lane slot per IR instruction (64 bits per lane, zero-
// extended); operands that the IR defines as uniform (EXEC, branch conditions, scalar addresses) are read from lane 0.
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>
#include <xmmintrin.h>

#include "../ir/eval.h"
#include "../ir/fp16.h"
#include "vi/gpu_xlat/interp.h"

#if __has_include("vi/runtime/job_system.h")
#include "vi/runtime/job_system.h"
#define VI_INTERP_HAVE_JOBS 1
#else
#define VI_INTERP_HAVE_JOBS 0
#endif

namespace vi::gpu_xlat::interp {

using ir::Inst;
using ir::Op;
using ir::Type;
using ir::ValueId;

uint64_t Memory::map(std::span<uint8_t> bytes) {
  constexpr uint64_t kGranule = 64 * 1024;
  const uint64_t va = next_va_;
  regions_.push_back({va, bytes});
  next_va_ = (va + bytes.size() + kGranule - 1) / kGranule * kGranule + kGranule;  // keep a 64 KiB unmapped gap
  return va;
}

uint8_t* Memory::find(uint64_t va, uint64_t size) const {
  const auto it = std::upper_bound(regions_.begin(), regions_.end(), va,
                                   [](uint64_t a, const Region& r) { return a < r.va; });
  if (it == regions_.begin()) return nullptr;
  const Region& r = *std::prev(it);
  const uint64_t off = va - r.va;
  if (off > r.bytes.size() || size > r.bytes.size() - off) return nullptr;
  return r.bytes.data() + off;
}

std::expected<std::vector<uint8_t>, std::string> build_kernarg(const ir::KernelInfo& info,
                                                               std::span<const std::vector<uint8_t>> explicit_args) {
  std::vector<uint8_t> seg((size_t{info.kernarg_size} + kKernargPadding - 1) / kKernargPadding * kKernargPadding, 0);
  size_t next = 0;
  for (const ir::KernelArgInfo& a : info.args) {
    if (a.value_kind.starts_with("hidden_")) continue;  // stays zero
    if (next >= explicit_args.size()) return std::unexpected("too few kernel arguments for " + info.name);
    const std::vector<uint8_t>& v = explicit_args[next++];
    if (v.size() != a.size) {
      return std::unexpected("argument '" + a.name + "' of " + info.name + " needs " + std::to_string(a.size) +
                             " bytes, got " + std::to_string(v.size()));
    }
    std::memcpy(seg.data() + a.offset, v.data(), v.size());
  }
  if (next != explicit_args.size()) return std::unexpected("too many kernel arguments for " + info.name);
  return seg;
}

namespace {

constexpr uint32_t kLanes = 32;

// ---- floating point under the kernel's float mode (FLOAT_DENORM_MODE: 0 flush src+dst, 1 flush dst, 2 flush src,
// 3 none). Host arithmetic is IEEE binary32 with round-to-nearest-even once MXCSR is the default (run_group).
struct FloatMode {
  bool src32, dst32, src16, dst16, ieee;
  explicit FloatMode(const ir::KernelInfo& i)
      : src32(i.denorm_mode_32 == 0 || i.denorm_mode_32 == 2),
        dst32(i.denorm_mode_32 == 0 || i.denorm_mode_32 == 1),
        src16(i.denorm_mode_16_64 == 0 || i.denorm_mode_16_64 == 2),
        dst16(i.denorm_mode_16_64 == 0 || i.denorm_mode_16_64 == 1),
        ieee(i.ieee_mode) {}
};

uint32_t flush32(uint32_t b) { return (b & 0x7F800000u) == 0 ? b & 0x80000000u : b; }
uint32_t flush16(uint32_t b) { return (b & 0x7C00u) == 0 ? b & 0x8000u : b; }
bool is_nan32(uint32_t b) { return (b & 0x7F800000u) == 0x7F800000u && (b & 0x7FFFFFu) != 0; }
bool is_snan32(uint32_t b) { return is_nan32(b) && (b & 0x400000u) == 0; }

// V_MIN_F32 / V_MAX_F32 pseudo-code (ISA guide §12.7, p.132-133).
uint32_t fminmax(uint32_t a, uint32_t b, bool max, bool ieee) {
  if (ieee && is_snan32(a)) return a | 0x400000u;
  if (ieee && is_snan32(b)) return b | 0x400000u;
  if (is_nan32(a)) return b;
  if (is_nan32(b)) return a;
  if (a == 0x00000000u && b == 0x80000000u) return max ? a : b;
  if (a == 0x80000000u && b == 0x00000000u) return max ? b : a;
  const float x = std::bit_cast<float>(a), y = std::bit_cast<float>(b);
  if (max) return (ieee ? x >= y : x > y) ? a : b;
  return x < y ? a : b;
}

std::string hex(uint64_t v) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
  return buf;
}

class GroupRunner {
 public:
  GroupRunner(const ir::Kernel& k, const Dispatch& d, const Memory& mem, uint64_t kernarg_va, const Options& opt,
              uint32_t linear)
      : k_(k), d_(d), mem_(mem), kernarg_va_(kernarg_va), opt_(opt), mode_(k.info), linear_(linear) {
    group_[0] = linear % d.grid[0];
    group_[1] = linear / d.grid[0] % d.grid[1];
    group_[2] = linear / (d.grid[0] * d.grid[1]);
  }

  std::optional<Error> run() {
    const uint32_t threads = d_.workgroup_size[0] * d_.workgroup_size[1] * d_.workgroup_size[2];
    const uint32_t nwaves = (threads + kLanes - 1) / kLanes;
    lds_.assign(k_.info.group_segment_fixed_size, 0);
    waves_.resize(nwaves);
    for (uint32_t w = 0; w < nwaves; ++w) {
      Wave& wave = waves_[w];
      wave.index = w;
      wave.block = k_.entry;
      wave.v.assign(k_.insts.size() * kLanes, 0);
      const uint32_t first = w * kLanes;
      const uint32_t active = std::min(kLanes, threads - first);
      wave.launch_exec = active == kLanes ? 0xFFFFFFFFu : (1u << active) - 1u;
    }
    // Cooperative round-robin: each live wave runs until s_barrier or s_endpgm; once every live wave waits at the
    // barrier, all of them continue (waves that ended do not participate).
    for (;;) {
      bool any_live = false;
      for (Wave& w : waves_) {
        if (w.done) continue;
        if (auto e = step(w)) return e;
        any_live |= !w.done;
      }
      if (!any_live) return std::nullopt;
    }
  }

 private:
  struct Wave {
    std::vector<uint64_t> v;
    uint32_t index = 0;
    uint32_t block = 0;
    size_t ip = 0;
    uint64_t steps = 0;
    uint32_t launch_exec = 0;
    bool done = false;
  };

  Error error(const Wave& w, uint64_t pc, std::string msg, std::optional<uint32_t> lane = std::nullopt,
              std::optional<uint64_t> address = std::nullopt) const {
    Error e;
    e.message = std::move(msg);
    e.pc = pc;
    e.lane = lane;
    e.address = address;
    e.workgroup = group_;
    e.wave = w.index;
    return e;
  }

  void jump(Wave& w, uint32_t to) {
    const ir::Block& b = k_.blocks[to];
    const auto& preds = b.preds;
    const size_t slot = static_cast<size_t>(std::find(preds.begin(), preds.end(), w.block) - preds.begin());
    // Phis read their operands before any of them is written (parallel copy).
    phi_tmp_.resize(b.phis.size() * kLanes);
    for (size_t i = 0; i < b.phis.size(); ++i) {
      const ValueId src = k_.insts[b.phis[i]].args[slot];
      std::copy_n(&w.v[size_t{src} * kLanes], kLanes, &phi_tmp_[i * kLanes]);
    }
    for (size_t i = 0; i < b.phis.size(); ++i) {
      std::copy_n(&phi_tmp_[i * kLanes], kLanes, &w.v[size_t{b.phis[i]} * kLanes]);
    }
    w.block = to;
    w.ip = 0;
  }

  std::optional<Error> step(Wave& w) {
    for (;;) {
      const ir::Block& b = k_.blocks[w.block];
      const ValueId id = b.body[w.ip++];
      const Inst& in = k_.insts[id];
      if (++w.steps > opt_.max_steps_per_wave) return error(w, in.pc, "step limit exceeded (non-terminating kernel?)");
      switch (in.op) {
        case Op::Barrier:  // yield: run() resumes this wave once every live wave got here
          return std::nullopt;
        case Op::End:
          w.done = true;
          return std::nullopt;
        case Op::Br:
          jump(w, b.succs[0]);
          break;
        case Op::CondBr:
          jump(w, (lanes(w, in.args[0])[0] & 1) != 0 ? b.succs[0] : b.succs[1]);
          break;
        default:
          if (auto e = execute(w, id, in)) return e;
      }
    }
  }

  uint64_t* lanes(Wave& w, ValueId v) { return &w.v[size_t{v} * kLanes]; }

  void trace(const Wave& w, uint64_t pc, uint32_t exec) const {
    if (opt_.exec_trace) opt_.exec_trace(ExecEvent{linear_, w.index, pc, exec});
  }

  uint64_t input(const Wave& w, const Inst& in, uint32_t lane) const {
    const uint32_t dim = static_cast<uint32_t>(in.imm);
    switch (static_cast<ir::InputKind>(in.aux)) {
      case ir::InputKind::PrivateSegmentBuffer: return 0;
      case ir::InputKind::KernargSegmentPtr: return dim == 0 ? kernarg_va_ & 0xFFFFFFFFu : kernarg_va_ >> 32;
      case ir::InputKind::WorkgroupId: return dim < 3 ? group_[dim] : 0;
      case ir::InputKind::WorkitemId: {
        const uint32_t id = w.index * kLanes + lane;  // flattened local id, x fastest
        const auto& s = d_.workgroup_size;
        const uint32_t xyz[3] = {id % s[0], id / s[0] % s[1], id / (s[0] * s[1])};
        return ((w.launch_exec >> lane) & 1) != 0 && dim < 3 ? xyz[dim] : 0;
      }
      case ir::InputKind::LaunchExec: return w.launch_exec;
    }
    return 0;
  }

  uint32_t f32_in(uint64_t b) const { return mode_.src32 ? flush32(static_cast<uint32_t>(b)) : static_cast<uint32_t>(b); }
  uint32_t f32_out(float f) const { return out32(std::bit_cast<uint32_t>(f)); }
  uint32_t out32(uint32_t b) const { return mode_.dst32 ? flush32(b) : b; }
  uint32_t f16_in(uint64_t b) const { return mode_.src16 ? flush16(b & 0xFFFFu) : static_cast<uint32_t>(b & 0xFFFFu); }
  uint32_t f16_out(uint32_t b) const { return mode_.dst16 ? flush16(b) : b; }

  std::optional<Error> execute(Wave& w, ValueId id, const Inst& in) {
    uint64_t* r = lanes(w, id);
    const size_t n = in.args.size();
    const uint64_t* a0 = n > 0 ? lanes(w, in.args[0]) : nullptr;
    const uint64_t* a1 = n > 1 ? lanes(w, in.args[1]) : nullptr;
    const uint64_t* a2 = n > 2 ? lanes(w, in.args[2]) : nullptr;
    auto f = [](uint64_t bits) { return std::bit_cast<float>(static_cast<uint32_t>(bits)); };
    auto bits = [](float x) { return std::bit_cast<uint32_t>(x); };

    if (ir::is_foldable(in.op)) {
      const Type t0 = k_.insts[in.args[0]].type;
      for (uint32_t l = 0; l < kLanes; ++l) {
        const uint64_t v[3] = {a0[l], n > 1 ? a1[l] : 0, n > 2 ? a2[l] : 0};
        r[l] = ir::eval_int(in.op, in.type, in.aux, v, t0);
      }
      return std::nullopt;
    }
    switch (in.op) {
      case Op::Undef: std::fill_n(r, kLanes, 0); break;
      case Op::Const: std::fill_n(r, kLanes, in.imm); break;
      case Op::Input:
        for (uint32_t l = 0; l < kLanes; ++l) r[l] = input(w, in, l);
        break;
      // Arithmetic NaN results follow the B2 NaN rule (ir.h, fp::nan_result32), not the host's NaN propagation.
      case Op::FAdd:
        for (uint32_t l = 0; l < kLanes; ++l) {
          const uint32_t x = f32_in(a0[l]), y = f32_in(a1[l]);
          r[l] = out32(fp::nan_result32(bits(f(x) + f(y)), x, y, 0));
        }
        break;
      case Op::FSub:
        for (uint32_t l = 0; l < kLanes; ++l) {
          const uint32_t x = f32_in(a0[l]), y = f32_in(a1[l]);
          r[l] = out32(fp::nan_result32(bits(f(x) - f(y)), x, y, 0));
        }
        break;
      case Op::FMul:
        if (in.type == Type::F16) {
          // The product of two binary16 values is exact in binary32, so rounding it once to binary16 is the IEEE
          // result.
          for (uint32_t l = 0; l < kLanes; ++l) {
            const uint32_t x = f16_in(a0[l]), y = f16_in(a1[l]);
            const float p = f(fp::f16_to_f32(static_cast<uint16_t>(x))) * f(fp::f16_to_f32(static_cast<uint16_t>(y)));
            r[l] = f16_out(fp::nan_result16(fp::f32_to_f16(bits(p)), x, y));
          }
        } else {
          for (uint32_t l = 0; l < kLanes; ++l) {
            const uint32_t x = f32_in(a0[l]), y = f32_in(a1[l]);
            r[l] = out32(fp::nan_result32(bits(f(x) * f(y)), x, y, 0));
          }
        }
        break;
      case Op::Fma:
        for (uint32_t l = 0; l < kLanes; ++l) {
          const uint32_t x = f32_in(a0[l]), y = f32_in(a1[l]), z = f32_in(a2[l]);
          r[l] = out32(fp::nan_result32(bits(std::fma(f(x), f(y), f(z))), x, y, z));
        }
        break;
      case Op::FMin:
      case Op::FMax:
        for (uint32_t l = 0; l < kLanes; ++l) {
          const uint32_t m = fminmax(f32_in(a0[l]), f32_in(a1[l]), in.op == Op::FMax, mode_.ieee);
          r[l] = mode_.dst32 ? flush32(m) : m;
        }
        break;
      case Op::FFloor:
        for (uint32_t l = 0; l < kLanes; ++l) {
          const uint32_t x = f32_in(a0[l]);
          r[l] = out32(fp::nan_result32(bits(std::floor(f(x))), x, 0, 0));
        }
        break;
      case Op::FNeg:
      case Op::FAbs: {
        const uint64_t sign = in.type == Type::F16 ? 0x8000u : 0x80000000u;
        for (uint32_t l = 0; l < kLanes; ++l) r[l] = in.op == Op::FNeg ? a0[l] ^ sign : a0[l] & ~sign;
        break;
      }
      case Op::CvtF32ToF16:
        for (uint32_t l = 0; l < kLanes; ++l) r[l] = f16_out(fp::f32_to_f16(f32_in(a0[l])));
        break;
      case Op::CvtF16ToF32:
        for (uint32_t l = 0; l < kLanes; ++l) r[l] = f32_out(f(fp::f16_to_f32(static_cast<uint16_t>(f16_in(a0[l])))));
        break;
      case Op::CvtU32ToF32:
        for (uint32_t l = 0; l < kLanes; ++l) r[l] = f32_out(static_cast<float>(static_cast<uint32_t>(a0[l])));
        break;
      case Op::LaneBit:
        for (uint32_t l = 0; l < kLanes; ++l) r[l] = (a0[l] >> l) & 1;
        break;
      case Op::Ballot: {
        const uint32_t exec = static_cast<uint32_t>(a1[0]);
        trace(w, in.pc, exec);
        uint32_t mask = 0;
        for (uint32_t l = 0; l < kLanes; ++l) mask |= static_cast<uint32_t>(((exec >> l) & a0[l] & 1) << l);
        std::fill_n(r, kLanes, mask);
        break;
      }
      case Op::ReadFirstLane: {
        const uint32_t exec = static_cast<uint32_t>(a1[0]);
        trace(w, in.pc, exec);
        std::fill_n(r, kLanes, a0[exec != 0 ? std::countr_zero(exec) : 0]);
        break;
      }
      case Op::Bpermute: {
        const uint32_t exec = static_cast<uint32_t>(a2[0]);
        trace(w, in.pc, exec);
        for (uint32_t l = 0; l < kLanes; ++l) {
          const uint32_t src = static_cast<uint32_t>(a0[l] >> 2) & (kLanes - 1);
          r[l] = ((exec >> src) & 1) != 0 ? a1[src] : 0;
        }
        break;
      }
      case Op::Predicate: {
        const uint32_t exec = static_cast<uint32_t>(a0[0]);
        trace(w, in.pc, exec);
        for (uint32_t l = 0; l < kLanes; ++l) r[l] = ((exec >> l) & 1) != 0 ? a1[l] : a2[l];
        break;
      }
      case Op::LoadScalar: {
        const uint64_t addr = a0[0] & ~uint64_t{3};  // the two LSBs are ignored (ISA guide §7.2.1)
        const uint8_t* p = mem_.find(addr, 4);
        if (p == nullptr) return error(w, in.pc, "scalar load outside every mapped buffer", std::nullopt, addr);
        uint32_t v;
        std::memcpy(&v, p, 4);
        std::fill_n(r, kLanes, v);
        break;
      }
      case Op::LoadGlobal:
      case Op::StoreGlobal:
      case Op::AtomicAddGlobal:
        return global(w, in, r, a0, a1, n > 2 ? a2 : a1);
      case Op::LoadLds:
      case Op::StoreLds:
        return lds(w, in, r, a0, a1, n > 2 ? a2 : a1);
      default:
        return error(w, in.pc, std::string("interpreter: unexpected op ") + ir::op_name(in.op));
    }
    return std::nullopt;
  }

  // a0 = address, a1 = data (stores / atomics), ex = EXEC operand. Active lanes run in lane order.
  std::optional<Error> global(Wave& w, const Inst& in, uint64_t* r, const uint64_t* a0, const uint64_t* a1,
                              const uint64_t* ex) {
    const uint32_t exec = static_cast<uint32_t>(ex[0]);
    trace(w, in.pc, exec);
    const uint32_t bytes = in.aux;
    std::fill_n(r, kLanes, 0);
    for (uint32_t l = 0; l < kLanes; ++l) {
      if (((exec >> l) & 1) == 0) continue;
      const uint64_t addr = a0[l];
      uint8_t* p = mem_.find(addr, bytes);
      if (p == nullptr) return error(w, in.pc, "global access outside every mapped buffer", l, addr);
      if (in.op == Op::LoadGlobal) {
        uint32_t v = 0;
        std::memcpy(&v, p, bytes);
        r[l] = v;
      } else if (in.op == Op::StoreGlobal) {
        const uint32_t v = static_cast<uint32_t>(a1[l]);
        std::memcpy(p, &v, bytes);
      } else {
        if (addr % 4 != 0 || reinterpret_cast<uintptr_t>(p) % alignof(uint32_t) != 0) {
          return error(w, in.pc, "misaligned global atomic", l, addr);
        }
        // Work-groups run concurrently: the read-modify-write is atomic on the host as well.
        std::atomic_ref<uint32_t> cell(*reinterpret_cast<uint32_t*>(p));
        r[l] = cell.fetch_add(static_cast<uint32_t>(a1[l]), std::memory_order_relaxed);
      }
    }
    return std::nullopt;
  }

  // LDS: 4-byte accesses inside the group segment; misalignment is a memory violation (ISA guide §3.11, p.22).
  std::optional<Error> lds(Wave& w, const Inst& in, uint64_t* r, const uint64_t* a0, const uint64_t* a1,
                           const uint64_t* ex) {
    const uint32_t exec = static_cast<uint32_t>(ex[0]);
    trace(w, in.pc, exec);
    std::fill_n(r, kLanes, 0);
    for (uint32_t l = 0; l < kLanes; ++l) {
      if (((exec >> l) & 1) == 0) continue;
      const uint64_t addr = a0[l] & 0xFFFFFFFFu;
      if (addr % 4 != 0) return error(w, in.pc, "misaligned LDS access", l, addr);
      if (addr + 4 > lds_.size()) {
        return error(w, in.pc, "LDS access outside the " + std::to_string(lds_.size()) + "-byte group segment", l, addr);
      }
      if (in.op == Op::LoadLds) {
        uint32_t v;
        std::memcpy(&v, &lds_[addr], 4);
        r[l] = v;
      } else {
        const uint32_t v = static_cast<uint32_t>(a1[l]);
        std::memcpy(&lds_[addr], &v, 4);
      }
    }
    return std::nullopt;
  }

  const ir::Kernel& k_;
  const Dispatch& d_;
  const Memory& mem_;
  uint64_t kernarg_va_;
  const Options& opt_;
  FloatMode mode_;
  uint32_t linear_;
  std::array<uint32_t, 3> group_{};
  std::vector<uint8_t> lds_;
  std::vector<Wave> waves_;
  std::vector<uint64_t> phi_tmp_;
};

// The interpreter's float results must not depend on the calling thread's MXCSR (a host library may have enabled
// FTZ / DAZ or another rounding mode): use the default control word - all exceptions masked, round to nearest even,
// no flush - for the duration of one work-group.
class DefaultMxcsr {
 public:
  DefaultMxcsr() : saved_(_mm_getcsr()) { _mm_setcsr(0x1F80u); }
  ~DefaultMxcsr() { _mm_setcsr(saved_); }
  DefaultMxcsr(const DefaultMxcsr&) = delete;
  DefaultMxcsr& operator=(const DefaultMxcsr&) = delete;

 private:
  unsigned saved_;
};

}  // namespace

std::expected<void, Error> run(const ir::Kernel& k, const Dispatch& d, const Memory& mem, uint64_t kernarg_va,
                               const Options& options) {
  uint64_t threads = 1;
  uint64_t groups = 1;
  for (int i = 0; i < 3; ++i) {
    if (d.grid[i] == 0 || d.workgroup_size[i] == 0) return std::unexpected(Error{"empty dispatch dimension"});
    threads *= d.workgroup_size[i];
    groups *= d.grid[i];
  }
  const uint64_t max_threads = k.info.max_flat_workgroup_size != 0 ? k.info.max_flat_workgroup_size : 1024;
  if (threads > max_threads) {
    return std::unexpected(Error{"work-group of " + std::to_string(threads) + " threads exceeds the kernel's limit of " +
                                 std::to_string(max_threads)});
  }
  if (groups > 0xFFFFFFFFu) return std::unexpected(Error{"too many work-groups"});
  if (mem.find(kernarg_va, k.info.kernarg_size) == nullptr) {
    return std::unexpected(Error{"the kernarg segment at " + hex(kernarg_va) + " is not mapped"});
  }
  const uint32_t n = static_cast<uint32_t>(groups);
  auto run_group = [&](uint32_t g) {
    const DefaultMxcsr fp_env;
    return GroupRunner(k, d, mem, kernarg_va, options, g).run();
  };
#if VI_INTERP_HAVE_JOBS
  if (options.jobs != nullptr) {
    std::vector<std::optional<Error>> errors(n);
    options.jobs->parallel_for(0, n, 1, [&](size_t b, size_t e) {
      for (size_t g = b; g < e; ++g) errors[g] = run_group(static_cast<uint32_t>(g));
    });
    for (auto& e : errors) {
      if (e) return std::unexpected(std::move(*e));
    }
    return {};
  }
#endif
  for (uint32_t g = 0; g < n; ++g) {
    if (auto e = run_group(g)) return std::unexpected(std::move(*e));
  }
  return {};
}

}  // namespace vi::gpu_xlat::interp
