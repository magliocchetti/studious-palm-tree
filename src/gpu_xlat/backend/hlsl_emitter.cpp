// B2 IR -> HLSL (vi/gpu_xlat/hlsl_emitter.h). The emitted text depends only on the IR and the options: values are
// renumbered in block order, helpers are emitted in a fixed order and only when used, so a kernel always gives the
// same bytes (golden-tested by test_hlsl_golden).
#include "vi/gpu_xlat/hlsl_emitter.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "vi/gpu_xlat/decoder.h"

namespace vi::gpu_xlat::hlsl {

const char* abi::to_string(FaultKind k) {
  switch (k) {
    case FaultKind::None: return "none";
    case FaultKind::GlobalOutOfBounds: return "global access outside the arena";
    case FaultKind::ScalarOutOfBounds: return "scalar load outside the kernarg segment and the arena";
    case FaultKind::MisalignedAtomic: return "misaligned global atomic";
    case FaultKind::LdsMisaligned: return "misaligned LDS access";
    case FaultKind::LdsOutOfBounds: return "LDS access outside the group segment";
    case FaultKind::StepLimit: return "step limit exceeded (non-terminating kernel?)";
    case FaultKind::PartialWave: return "a host wave is not 32 lanes wide or not full";
  }
  return "unknown fault";
}

const char* to_string(BpermuteLowering b) {
  return b == BpermuteLowering::ReadLaneAt ? "read_lane_at" : "uniform_loop";
}

namespace {

using ir::Inst;
using ir::Op;
using ir::Type;
using ir::ValueId;

constexpr uint32_t kWave = 32;

// The HLSL texts below write these fault kinds as literals (vi_fault_at(1u, ...)).
using abi::FaultKind;
static_assert(static_cast<uint32_t>(FaultKind::GlobalOutOfBounds) == 1 &&
              static_cast<uint32_t>(FaultKind::ScalarOutOfBounds) == 2 &&
              static_cast<uint32_t>(FaultKind::MisalignedAtomic) == 3 &&
              static_cast<uint32_t>(FaultKind::LdsMisaligned) == 4 &&
              static_cast<uint32_t>(FaultKind::LdsOutOfBounds) == 5 &&
              static_cast<uint32_t>(FaultKind::StepLimit) == 6 &&
              static_cast<uint32_t>(FaultKind::PartialWave) == 7);

template <class... A>
std::string fmt(const char* f, A... args) {
  char buf[512];
  std::snprintf(buf, sizeof buf, f, args...);
  return buf;
}

std::string hex32(uint64_t v) { return fmt("0x%Xu", static_cast<unsigned>(v & 0xFFFFFFFFu)); }

// Kernel names are ELF symbol bytes: anything but printable ASCII becomes '?', so a name cannot end its comment line
// and inject HLSL past the in-shader bounds checks.
std::string printable(std::string s) {
  for (char& c : s) {
    if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E) c = '?';
  }
  return s;
}

// ---- HLSL helper library. Helpers are emitted in enum order (dependencies first) and only when used.
enum Helper : uint32_t {
  kFloat32Mode, kFloat16Mode, kF16Bits, kNan32, kNan16, kFAdd, kFSub, kFMul, kFFloor, kCvtF32U32, kFMinMax, kFma,
  kCvtF32F16, kCvtF16F32, kFMul16, kBfe, kReadFirstLane, kBpermute, kArena, kGlobalLoad, kGlobalStore,
  kGlobalAtomicAdd, kScalarLoad, kLds, kHelperCount
};
static_assert(kHelperCount <= 32, "helpers are a 32-bit mask");

uint32_t deps(Helper h) {
  constexpr uint32_t f32 = 1u << kFloat32Mode, f16 = 1u << kFloat16Mode, bits16 = 1u << kF16Bits;
  constexpr uint32_t nan32 = 1u << kNan32, nan16 = 1u << kNan16;
  constexpr uint32_t arena = 1u << kArena;
  switch (h) {
    case kFAdd: case kFSub: case kFMul: case kFFloor: case kFMinMax: case kFma: return f32 | nan32;
    case kCvtF32U32: return f32;
    case kCvtF32F16: case kCvtF16F32: return f32 | f16 | bits16;
    case kFMul16: return f16 | bits16 | nan16;
    case kGlobalLoad: case kGlobalStore: case kGlobalAtomicAdd: case kScalarLoad: return arena;
    default: return 0;
  }
}

constexpr char kF16BitsText[] = R"(
// IEEE binary16 <-> binary32 bits, nearest even (integer code: exact on any device).
uint vi_f32_to_f16(uint x) {
  const uint sign = (x >> 16) & 0x8000u;
  const uint ex = (x >> 23) & 0xFFu;
  const uint mant = x & 0x7FFFFFu;
  if (ex == 0xFFu) return sign | 0x7C00u | (mant != 0u ? 0x200u | (mant >> 13) : 0u);
  const int e = int(ex) - 112;
  if (e >= 0x1F) return sign | 0x7C00u;
  uint k;
  uint rem;
  uint halfway;
  if (e <= 0) {
    if (ex == 0u) return sign;
    const uint shift = uint(14 - e);
    if (shift > 24u) return sign;
    const uint m = mant | 0x800000u;
    k = m >> shift;
    rem = m & ((1u << shift) - 1u);
    halfway = 1u << (shift - 1u);
  } else {
    k = (uint(e) << 10) | (mant >> 13);
    rem = mant & 0x1FFFu;
    halfway = 0x1000u;
  }
  if (rem > halfway || (rem == halfway && (k & 1u) != 0u)) ++k;
  return sign | k;
}
uint vi_f16_to_f32(uint h) {
  const uint sign = (h & 0x8000u) << 16;
  const uint ex = (h >> 10) & 0x1Fu;
  const uint mant = h & 0x3FFu;
  if (ex == 0x1Fu) return sign | 0x7F800000u | (mant << 13);
  if (ex != 0u) return sign | ((ex + 112u) << 23) | (mant << 13);
  if (mant == 0u) return sign;
  const uint top = firstbithigh(mant);
  return sign | ((top + 103u) << 23) | (((mant << (10u - top)) & 0x3FFu) << 13);
}
)";

// The B2 NaN rule (ir.h): D3D leaves the bits of a NaN result open, so they are computed here.
constexpr char kNan32Text[] = R"(
bool vi_is_nan32(uint b) { return (b & 0x7F800000u) == 0x7F800000u && (b & 0x7FFFFFu) != 0u; }
// A NaN result is the first NaN operand, quieted, else the default NaN (B2 NaN rule, ir.h).
uint vi_nan32(uint r, uint a, uint b, uint c) {
  if (!vi_is_nan32(r)) return r;
  if (vi_is_nan32(a)) return a | 0x400000u;
  if (vi_is_nan32(b)) return b | 0x400000u;
  if (vi_is_nan32(c)) return c | 0x400000u;
  return 0xFFC00000u;
}
)";
constexpr char kNan16Text[] = R"(
bool vi_is_nan16(uint h) { return (h & 0x7C00u) == 0x7C00u && (h & 0x3FFu) != 0u; }
uint vi_nan16(uint r, uint a, uint b) {
  if (!vi_is_nan16(r)) return r;
  if (vi_is_nan16(a)) return a | 0x200u;
  if (vi_is_nan16(b)) return b | 0x200u;
  return 0xFE00u;
}
)";
constexpr char kFAddText[] = R"(
uint vi_fadd(uint a, uint b) {
  a = vi_f32_in(a);
  b = vi_f32_in(b);
  precise float r = asfloat(a) + asfloat(b);
  return vi_f32_out(vi_nan32(asuint(r), a, b, 0u));
}
)";
constexpr char kFSubText[] = R"(
uint vi_fsub(uint a, uint b) {
  a = vi_f32_in(a);
  b = vi_f32_in(b);
  precise float r = asfloat(a) - asfloat(b);
  return vi_f32_out(vi_nan32(asuint(r), a, b, 0u));
}
)";
constexpr char kFMulText[] = R"(
uint vi_fmul(uint a, uint b) {
  a = vi_f32_in(a);
  b = vi_f32_in(b);
  precise float r = asfloat(a) * asfloat(b);
  return vi_f32_out(vi_nan32(asuint(r), a, b, 0u));
}
)";
constexpr char kFFloorText[] = R"(
uint vi_ffloor(uint a) {
  a = vi_f32_in(a);
  precise float r = floor(asfloat(a));
  return vi_f32_out(vi_nan32(asuint(r), a, 0u, 0u));
}
)";
constexpr char kCvtF32U32Text[] = R"(
// u32 -> f32, nearest even: both 16-bit halves convert exactly, so the one rounding is the IEEE addition.
uint vi_cvt_f32_u32(uint a) {
  precise float r = float(a >> 16) * 65536.0f + float(a & 0xFFFFu);
  return vi_f32_out(asuint(r));
}
)";
constexpr char kFMinMaxText[] = R"(
// Total order of non-NaN binary32 bits as unsigned keys (the zero pair is decided before the keys are compared).
uint vi_order32(uint b) { return (b & 0x80000000u) != 0u ? ~b : b | 0x80000000u; }
// V_MIN_F32 / V_MAX_F32 pseudo-code (RDNA2 ISA guide §12.7, p.132-133), as the B2 interpreter runs it.
uint vi_fminmax(uint a, uint b, bool is_max) {
  a = vi_f32_in(a);
  b = vi_f32_in(b);
  uint r;
  if (VI_IEEE && vi_is_nan32(a) && (a & 0x400000u) == 0u) r = a | 0x400000u;
  else if (VI_IEEE && vi_is_nan32(b) && (b & 0x400000u) == 0u) r = b | 0x400000u;
  else if (vi_is_nan32(a)) r = b;
  else if (vi_is_nan32(b)) r = a;
  else if (a == 0x00000000u && b == 0x80000000u) r = is_max ? a : b;
  else if (a == 0x80000000u && b == 0x00000000u) r = is_max ? b : a;
  else if (is_max) r = (VI_IEEE ? vi_order32(a) >= vi_order32(b) : vi_order32(a) > vi_order32(b)) ? a : b;
  else r = vi_order32(a) < vi_order32(b) ? a : b;
  return vi_f32_out(r);
}
)";
constexpr char kFmaText[] = R"(
// Fused f32 multiply-add, correctly rounded. HLSL has no f32 fma (fma() is binary64 only, mad() may be unfused):
// the product is exact in binary64 (24 + 24 significand bits); the binary64 sum is made round-to-odd with its exact
// TwoSum error term (Knuth, TAOCP vol. 2, 4.2.2); rounding a round-to-odd binary64 value to binary32 is correctly
// rounded because 53 >= 24 + 2 (Boldo and Melquiond, "Emulation of FMA and correctly rounded sums: proved
// algorithms using rounding to odd", IEEE Trans. Computers 57(4), 2008).
uint vi_fma(uint a, uint b, uint c) {
  a = vi_f32_in(a);
  b = vi_f32_in(b);
  c = vi_f32_in(c);
  precise double x = double(asfloat(a)) * double(asfloat(b));
  precise double y = double(asfloat(c));
  precise double s = x + y;
  precise double t = s - x;
  precise double e = (x - (s - t)) + (y - t);
  uint lo;
  uint hi;
  asuint(s, lo, hi);
  if ((hi & 0x7FF00000u) != 0x7FF00000u && e != 0.0 && (lo & 1u) == 0u) {
    uint64_t bits = (uint64_t(hi) << 32) | lo;
    bits += (e > 0.0) == (s > 0.0) ? 1ull : 0xFFFFFFFFFFFFFFFFull;  // one binary64 ulp toward x + y
    s = asdouble(uint(bits), uint(bits >> 32));
  }
  precise float r = float(s);
  return vi_f32_out(vi_nan32(asuint(r), a, b, c));
}
)";
constexpr char kCvtF32F16Text[] = R"(
uint vi_cvt_f32_f16(uint h) { return vi_f32_out(vi_f16_to_f32(vi_f16_in(h))); }
)";
constexpr char kCvtF16F32Text[] = R"(
uint vi_cvt_f16_f32(uint f) { return vi_f16_out(vi_f32_to_f16(vi_f32_in(f))); }
)";
constexpr char kFMul16Text[] = R"(
// binary16 product: exact in binary32 (11 + 11 significand bits, no overflow or denormal), rounded once to binary16.
uint vi_fmul16(uint a, uint b) {
  a = vi_f16_in(a);
  b = vi_f16_in(b);
  precise float r = asfloat(vi_f16_to_f32(a)) * asfloat(vi_f16_to_f32(b));
  return vi_f16_out(vi_nan16(vi_f32_to_f16(asuint(r)), a, b));
}
)";
constexpr char kBfeText[] = R"(
// Bits [offset, offset + width) of x (offset and width use bits 4:0; width 0 gives 0).
uint vi_bfe_u(uint x, uint offset, uint width) {
  offset &= 31u;
  width &= 31u;
  return width == 0u ? 0u : (x >> offset) & ((1u << width) - 1u);
}
uint vi_bfe_s(uint x, uint offset, uint width) {
  offset &= 31u;
  width &= 31u;
  if (width == 0u) return 0u;
  const int s = int(x) >> offset;
  return uint((s << (32u - width)) >> (32u - width));
}
)";
constexpr char kReadFirstLaneText[] = R"(
// Not WaveReadLaneFirst: every host lane is active (EXEC is data), so that would always read lane 0.
uint vi_readfirstlane(uint x, uint exec) { return WaveReadLaneAt(x, exec != 0u ? firstbitlow(exec) : 0u); }
)";
constexpr char kBpermuteReadLaneAtText[] = R"(
// DS_BPERMUTE_B32: lane ((index >> 2) & 31) of data, 0 when that lane is inactive. WaveReadLaneAt with a per-lane
// index (test_gpu_wave_ops checks this lowering on the device).
uint vi_bpermute(uint index, uint data, uint exec) {
  const uint src = (index >> 2) & 31u;
  const uint v = WaveReadLaneAt(data, src);
  return ((exec >> src) & 1u) != 0u ? v : 0u;
}
)";
constexpr char kBpermuteLoopText[] = R"(
// DS_BPERMUTE_B32: lane ((index >> 2) & 31) of data, 0 when that lane is inactive. 32 reads at wave-uniform
// indices: defined for any device, unlike a per-lane WaveReadLaneAt index.
uint vi_bpermute(uint index, uint data, uint exec) {
  const uint src = (index >> 2) & 31u;
  uint v = 0u;
  for (uint l = 0u; l < 32u; ++l) {
    const uint t = WaveReadLaneAt(data, l);
    if (l == src) v = t;
  }
  return ((exec >> src) & 1u) != 0u ? v : 0u;
}
)";
constexpr char kArenaText[] = R"(
uint64_t vi_arena_offset(uint64_t va) {
  return va - ((uint64_t(vi_launch.arena_base_hi) << 32) | vi_launch.arena_base_lo);
}
bool vi_in_arena(uint64_t offset, uint bytes) {
  const uint64_t size = vi_launch.arena_size;
  return offset < size && size - offset >= bytes;
}
// Little-endian `bytes` (1, 2 or 4) at any in-bounds offset; the arena size is a multiple of 4.
uint vi_arena_read(uint offset, uint bytes) {
  const uint word = offset & ~3u;
  const uint shift = (offset & 3u) * 8u;
  uint v = vi_arena.Load(word) >> shift;
  if (shift != 0u && shift + bytes * 8u > 32u) v |= vi_arena.Load(word + 4u) << (32u - shift);
  return bytes == 4u ? v : v & ((1u << (bytes * 8u)) - 1u);
}
// Narrow or unaligned stores change only their own bytes (atomic AND then OR on each covered word), so lanes storing
// neighbouring halves of one word cannot overwrite each other.
void vi_arena_write(uint offset, uint bytes, uint v) {
  if (bytes == 4u && (offset & 3u) == 0u) {
    vi_arena.Store(offset, v);
    return;
  }
  const uint word = offset & ~3u;
  const uint shift = (offset & 3u) * 8u;
  const uint mask = bytes == 4u ? 0xFFFFFFFFu : (1u << (bytes * 8u)) - 1u;
  v &= mask;
  vi_arena.InterlockedAnd(word, ~(mask << shift));
  vi_arena.InterlockedOr(word, v << shift);
  if (shift != 0u && shift + bytes * 8u > 32u) {
    vi_arena.InterlockedAnd(word + 4u, ~(mask >> (32u - shift)));
    vi_arena.InterlockedOr(word + 4u, v >> (32u - shift));
  }
}
)";
constexpr char kGlobalLoadText[] = R"(
uint vi_gload(uint64_t va, uint bytes, uint exec, uint pc) {
  if (!vi_active(exec)) return 0u;
  const uint64_t offset = vi_arena_offset(va);
  if (!vi_in_arena(offset, bytes)) {
    vi_fault_at(1u, pc, WaveGetLaneIndex(), va);
    return 0u;
  }
  return vi_arena_read(uint(offset), bytes);
}
)";
constexpr char kGlobalStoreText[] = R"(
void vi_gstore(uint64_t va, uint v, uint bytes, uint exec, uint pc) {
  if (!vi_active(exec)) return;
  const uint64_t offset = vi_arena_offset(va);
  if (!vi_in_arena(offset, bytes)) {
    vi_fault_at(1u, pc, WaveGetLaneIndex(), va);
    return;
  }
  vi_arena_write(uint(offset), bytes, v);
}
)";
constexpr char kGlobalAtomicAddText[] = R"(
uint vi_gatomic_add(uint64_t va, uint v, uint exec, uint pc) {
  if (!vi_active(exec)) return 0u;
  const uint64_t offset = vi_arena_offset(va);
  if (!vi_in_arena(offset, 4u)) {
    vi_fault_at(1u, pc, WaveGetLaneIndex(), va);
    return 0u;
  }
  if ((uint(offset) & 3u) != 0u) {
    vi_fault_at(3u, pc, WaveGetLaneIndex(), va);
    return 0u;
  }
  uint old;
  vi_arena.InterlockedAdd(uint(offset), v, old);
  return old;
}
)";
constexpr char kScalarLoadText[] = R"(
// Scalar loads ignore address bits 1:0 (RDNA2 ISA guide §7.2.1) and read the kernarg segment or the arena.
uint vi_sload(uint64_t va, uint pc) {
  va &= ~3ull;
  const uint64_t k = va - ((uint64_t(vi_launch.kernarg_base_hi) << 32) | vi_launch.kernarg_base_lo);
  const uint64_t ksize = vi_launch.kernarg_size;
  if (k < ksize && ksize - k >= 4u) return vi_kernarg.Load(uint(k));
  const uint64_t offset = vi_arena_offset(va);
  if (vi_in_arena(offset, 4u)) return vi_arena.Load(uint(offset));
  vi_fault_at(2u, pc, VI_NO_LANE, va);
  return 0u;
}
)";

class Emitter {
 public:
  Emitter(const ir::Kernel& k, const EmitOptions& o) : k_(k), o_(o) {}

  std::expected<Shader, Error> run() {
    const ir::KernelInfo& info = k_.info;
    if (info.wave_size != kWave) return fail("only wave32 kernels are supported");
    for (uint32_t d : o_.workgroup_size) {
      if (d == 0) return fail("empty work-group dimension");
    }
    const uint64_t items = uint64_t{o_.workgroup_size[0]} * o_.workgroup_size[1] * o_.workgroup_size[2];
    const uint64_t limit = info.max_flat_workgroup_size != 0 ? info.max_flat_workgroup_size : kMaxThreadsPerGroup;
    if (items > limit || items > kMaxThreadsPerGroup) {
      return fail(fmt("work-group of %llu work-items exceeds the limit of %llu (kernel .max_flat_workgroup_size, "
                      "D3D12 %u threads per group)",
                      static_cast<unsigned long long>(items), static_cast<unsigned long long>(limit),
                      kMaxThreadsPerGroup));
    }
    items_ = static_cast<uint32_t>(items);
    threads_ = (items_ + kWave - 1) / kWave * kWave;

    // LDS plus the wave counter and the scheduler slots. AtomicInt64OnGroupSharedSupported = false matters only for
    // 64-bit LDS atomics, which check_translatable refuses on the machine code.
    lds_bytes_ = info.group_segment_fixed_size;
    lds_words_ = (lds_bytes_ + 3) / 4;
    gs_bytes_ = lds_words_ * 4 + kGroupSharedOverheadBytes;
    if (gs_bytes_ > o_.max_groupshared_bytes) {
      return fail(fmt("LDS of %u bytes (+%u for the wave counter and the scheduler) exceeds the groupshared limit of "
                      "%u bytes",
                      lds_bytes_, kGroupSharedOverheadBytes, o_.max_groupshared_bytes));
    }
    for (const ir::Block& b : k_.blocks) {
      if (b.end_pc > 0xFFFFFFFFu) return fail("code above 4 GiB: pcs are reported as 32-bit values");
    }
    plan_segments();
    number_values();
    if (auto r = collect_helpers(); !r) return std::unexpected(r.error());

    Shader sh;
    sh.name = info.name;
    sh.workgroup_size = o_.workgroup_size;
    sh.threads = threads_;
    sh.groupshared_bytes = gs_bytes_;
    sh.profile = gs_bytes_ > kDefaultGroupSharedBytes ? "cs_6_10" : "cs_6_6";
    // -denorm applies to f32 operations only; modes 1 and 2 (one side flushed) run under "preserve" with the
    // explicit flushes of vi_f32_in / vi_f32_out.
    sh.denorm = info.denorm_mode_32 == 0 ? "ftz" : "preserve";
    sh.uses_bpermute = (helpers_ & (1u << kBpermute)) != 0;
    sh.bpermute = o_.bpermute;
    sh.barrier_points = barrier_points_;
    sh.sync_points = sync_points_;
    std::string body;
    for (uint32_t b = 0; b < k_.blocks.size(); ++b) emit_block(body, b);
    sh.source = prelude(sh) + entry(sh, body);
    return sh;
  }

 private:
  std::unexpected<Error> fail(std::string msg) const {
    return std::unexpected(Error{k_.info.name + ": " + std::move(msg), k_.info.code_pc});
  }

  const Inst& inst(ValueId v) const { return k_.insts[v]; }
  static bool inlined(const Inst& in) { return in.op == Op::Const || in.op == Op::Undef; }
  static const char* hlsl_type(Type t) { return t == Type::I64 ? "uint64_t" : "uint"; }

  // ---- dispatcher cases. A block is split after every s_barrier and before every LDS access that needs a sync
  // point; each piece (segment) is one case of the dispatcher switch. Segment 0 of block b is case b, so a kernel
  // without barriers and sync points keeps one case per block.
  struct Break {
    size_t index;  // body index: the s_barrier (the next segment starts after it) or the LDS access (it starts there)
    bool barrier;
  };

  // LDS hazard state of a wave since its last s_barrier or sync point (a join takes the maximum).
  enum Lds : uint8_t { kLdsNone, kLdsRead, kLdsWritten };

  // Scans block b from state `s`; with `breaks`, records where a sync point or s_barrier splits it.
  uint8_t scan_lds(uint32_t b, uint8_t s, std::vector<Break>* breaks) const {
    const auto& body = k_.blocks[b].body;
    for (size_t i = 0; i < body.size(); ++i) {
      const Op op = inst(body[i]).op;
      if (op == Op::Barrier) {
        s = kLdsNone;
        if (breaks != nullptr) breaks->push_back({i, true});
        continue;
      }
      const bool load = op == Op::LoadLds;
      const bool store = op == Op::StoreLds;
      if (!load && !store) continue;
      // Another lane of the wave may touch the same bytes: read after write, write after read or write after write.
      if (s == kLdsWritten || (store && s == kLdsRead)) {
        s = kLdsNone;
        if (breaks != nullptr) breaks->push_back({i, false});
      }
      s = std::max<uint8_t>(s, store ? kLdsWritten : kLdsRead);
    }
    return s;
  }

  void plan_segments() {
    const uint32_t nb = static_cast<uint32_t>(k_.blocks.size());
    std::vector<uint8_t> out(nb, kLdsNone);
    auto in_state = [&](uint32_t b) {
      uint8_t s = kLdsNone;
      for (uint32_t p : k_.blocks[b].preds) s = std::max(s, out[p]);
      return s;
    };
    for (bool changed = true; changed;) {  // monotone over a 3-value lattice: terminates
      changed = false;
      for (uint32_t b = 0; b < nb; ++b) {
        const uint8_t o = scan_lds(b, in_state(b), nullptr);
        if (o != out[b]) {
          out[b] = o;
          changed = true;
        }
      }
    }
    breaks_.assign(nb, {});
    labels_.assign(nb, {});
    seg_.assign(k_.insts.size(), 0);
    uint32_t next_label = nb;
    for (uint32_t b = 0; b < nb; ++b) {
      scan_lds(b, in_state(b), &breaks_[b]);
      labels_[b].push_back(b);
      for (const Break& br : breaks_[b]) {
        labels_[b].push_back(next_label++);
        (br.barrier ? barrier_points_ : sync_points_) += 1;
      }
      size_t seg = 0;
      const auto& body = k_.blocks[b].body;
      for (ValueId v : k_.blocks[b].phis) seg_[v] = labels_[b][0];
      for (size_t i = 0; i < body.size(); ++i) {
        // A sync point splits before its LDS access; an s_barrier ends its segment.
        if (seg < breaks_[b].size() && !breaks_[b][seg].barrier && breaks_[b][seg].index == i) ++seg;
        seg_[body[i]] = labels_[b][seg];
        if (seg < breaks_[b].size() && breaks_[b][seg].barrier && breaks_[b][seg].index == i) ++seg;
      }
    }
  }

  // Values get names in block order; a value lives at function scope (a loop-carried variable of the dispatcher)
  // when it is a phi or is used outside its dispatcher case (a phi operand is used at the end of the matching
  // predecessor).
  void number_values() {
    name_.assign(k_.insts.size(), ~0u);
    global_.assign(k_.insts.size(), 0);
    uint32_t next = 0;
    for (const ir::Block& b : k_.blocks) {
      for (ValueId v : b.phis) name_[v] = next++;
      for (ValueId v : b.body) {
        if (inst(v).type != Type::None && !inlined(inst(v))) name_[v] = next++;
      }
    }
    auto use = [&](ValueId v, uint32_t label) {
      if (!inlined(inst(v)) && (inst(v).op == Op::Phi || seg_[v] != label)) global_[v] = 1;
    };
    for (uint32_t bi = 0; bi < k_.blocks.size(); ++bi) {
      const ir::Block& b = k_.blocks[bi];
      for (ValueId v : b.phis) {
        global_[v] = 1;
        const auto& args = inst(v).args;
        for (size_t s = 0; s < args.size() && s < b.preds.size(); ++s) use(args[s], labels_[b.preds[s]].back());
      }
      for (ValueId v : b.body) {
        for (ValueId a : inst(v).args) use(a, seg_[v]);
      }
    }
  }

  // True when `e` needs no parentheses as an operand of ^: a name, or a name or nothing followed by one bracketed
  // group that ends the text (a call or an already parenthesised expression).
  static bool atomic(const std::string& e) {
    auto name_char = [](char c) {
      return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '.';
    };
    size_t i = 0;
    while (i < e.size() && name_char(e[i])) ++i;
    if (i == e.size()) return !e.empty();
    if (e[i] != '(' || e.back() != ')') return false;
    int depth = 0;
    for (size_t j = i; j < e.size(); ++j) {
      depth += e[j] == '(' ? 1 : e[j] == ')' ? -1 : 0;
      if (depth == 0 && j + 1 != e.size()) return false;  // the group closes before the end
    }
    return depth == 0;
  }

  // The value written to loop-carried variable `dest`, salted (shader shape notes in hlsl_emitter.h): no two
  // loop-carried variables ever receive the same SSA value.
  std::string salted(const std::string& value, ValueId dest) const {
    if (!o_.salt_loop_carried) return value;
    const std::string v = atomic(value) ? value : "(" + value + ")";
    const std::string salt = fmt("VI_SALT(%uu)", name_[dest]);
    return v + " ^ " + (inst(dest).type == Type::I64 ? "uint64_t(" + salt + ")" : salt);
  }

  void need(Helper h) { helpers_ |= (1u << h) | deps(h); }

  // Marks the helpers the kernel uses; refuses operations the emitter has no lowering for (the IR verifier's type
  // rules, re-checked because emit() accepts any kernel).
  std::expected<void, Error> collect_helpers() {
    for (const ir::Block& b : k_.blocks) {
      for (ValueId v : b.body) {
        const Inst& in = inst(v);
        if (in.op == Op::Phi || (in.type != Type::None && !inlined(in) && rhs(in).empty())) {
          return std::unexpected(Error{fmt("%s: no HLSL lowering for %s %s", k_.info.name.c_str(), ir::op_name(in.op),
                                           ir::type_name(in.type)),
                                       in.pc});
        }
        switch (in.op) {
          case Op::FAdd: need(kFAdd); break;
          case Op::FSub: need(kFSub); break;
          case Op::FMul: need(in.type == Type::F16 ? kFMul16 : kFMul); break;
          case Op::Fma: need(kFma); break;
          case Op::FMin: case Op::FMax: need(kFMinMax); break;
          case Op::FFloor: need(kFFloor); break;
          case Op::CvtF32ToF16: need(kCvtF16F32); break;
          case Op::CvtF16ToF32: need(kCvtF32F16); break;
          case Op::CvtU32ToF32: need(kCvtF32U32); break;
          case Op::BfeU: case Op::BfeS: need(kBfe); break;
          case Op::ReadFirstLane: need(kReadFirstLane); break;
          case Op::Bpermute: need(kBpermute); break;
          case Op::LoadGlobal: need(kGlobalLoad); break;
          case Op::StoreGlobal: need(kGlobalStore); break;
          case Op::AtomicAddGlobal: need(kGlobalAtomicAdd); break;
          case Op::LoadScalar: need(kScalarLoad); break;
          case Op::LoadLds: case Op::StoreLds: need(kLds); break;
          default: break;
        }
        if ((in.op == Op::FAdd || in.op == Op::FSub || in.op == Op::Fma || in.op == Op::FMin || in.op == Op::FMax ||
             in.op == Op::FFloor) && in.type != Type::F32) {
          return std::unexpected(Error{fmt("%s: %s on %s is not supported", k_.info.name.c_str(), ir::op_name(in.op),
                                           ir::type_name(in.type)),
                                       in.pc});
        }
      }
    }
    return {};
  }

  // ---- expressions
  std::string ref(ValueId v) const {
    const Inst& in = inst(v);
    if (in.op == Op::Undef) return in.type == Type::I64 ? "0ull" : "0u";
    if (in.op == Op::Const) {
      if (in.type == Type::I64) return fmt("0x%llXull", static_cast<unsigned long long>(in.imm));
      if (in.type == Type::I1) return (in.imm & 1) != 0 ? "1u" : "0u";
      return hex32(in.imm);
    }
    return fmt("v%u", name_[v]);
  }

  // Signed view of an integer value of type t (I1 is 0 / -1).
  static std::string signed_view(const std::string& x, Type t) {
    if (t == Type::I64) return "int64_t(" + x + ")";
    if (t == Type::I1) return "int(0u - " + x + ")";
    return "int(" + x + ")";
  }

  std::string rhs(const Inst& in) const {
    const auto& args = in.args;
    auto a = [&](size_t i) { return ref(args[i]); };
    const Type t = in.type;
    const bool i1 = t == Type::I1;
    const bool i64 = t == Type::I64;
    auto mask1 = [&](const std::string& e) { return i1 ? "((" + e + ") & 1u)" : e; };
    auto count = [&](size_t i) {
      const Inst& c = inst(args[i]);
      if (c.op == Op::Const) return hex32(c.imm & (i64 ? 63 : 31));
      return "(" + a(i) + (i64 ? " & 63u)" : " & 31u)");
    };
    auto sel = [&](const std::string& c, const std::string& x, const std::string& y) {
      return "(" + c + " ? " + x + " : " + y + ")";
    };
    switch (in.op) {
      case Op::Input: {
        const char* dim = in.imm == 0 ? "x" : in.imm == 1 ? "y" : "z";
        switch (static_cast<ir::InputKind>(in.aux)) {
          case ir::InputKind::PrivateSegmentBuffer: return "0u";
          case ir::InputKind::KernargSegmentPtr:
            return in.imm == 0 ? "vi_launch.kernarg_base_lo" : "vi_launch.kernarg_base_hi";
          case ir::InputKind::WorkgroupId: return std::string("vi_group.") + dim;
          case ir::InputKind::WorkitemId: return std::string("vi_local.") + dim;
          case ir::InputKind::LaunchExec: return "vi_launch_exec";
        }
        return "0u";
      }
      case Op::Add: return mask1(a(0) + " + " + a(1));
      case Op::Sub: return mask1(a(0) + " - " + a(1));
      case Op::Mul: return mask1(a(0) + " * " + a(1));
      case Op::MulHiU: return "uint((uint64_t(" + a(0) + ") * uint64_t(" + a(1) + ")) >> 32)";
      case Op::MulHiS:
        return "uint(uint64_t(int64_t(int(" + a(0) + ")) * int64_t(int(" + a(1) + "))) >> 32)";
      case Op::And: return "(" + a(0) + " & " + a(1) + ")";
      case Op::Or: return "(" + a(0) + " | " + a(1) + ")";
      case Op::Xor: return "(" + a(0) + " ^ " + a(1) + ")";
      case Op::Not: return i1 ? "(" + a(0) + " ^ 1u)" : "(~" + a(0) + ")";
      // The count is taken modulo the width; a 1-bit value shifts by 0.
      case Op::Shl: return i1 ? a(0) : "(" + a(0) + " << " + count(1) + ")";
      case Op::LShr: return i1 ? a(0) : "(" + a(0) + " >> " + count(1) + ")";
      case Op::AShr:
        if (i1) return a(0);
        return i64 ? "uint64_t(int64_t(" + a(0) + ") >> " + count(1) + ")"
                   : "uint(int(" + a(0) + ") >> " + count(1) + ")";
      case Op::UMin: return sel(a(0) + " < " + a(1), a(0), a(1));
      case Op::UMax: return sel(a(0) + " > " + a(1), a(0), a(1));
      case Op::SMin: return sel(signed_view(a(0), t) + " < " + signed_view(a(1), t), a(0), a(1));
      case Op::SMax: return sel(signed_view(a(0), t) + " > " + signed_view(a(1), t), a(0), a(1));
      case Op::BfeU: return "vi_bfe_u(" + a(0) + ", " + a(1) + ", " + a(2) + ")";
      case Op::BfeS: return "vi_bfe_s(" + a(0) + ", " + a(1) + ", " + a(2) + ")";
      case Op::ICmp: {
        const Type t0 = inst(args[0]).type;
        static const char* const ops[] = {"==", "!=", "<", "<=", ">", ">=", "<", "<=", ">", ">="};
        const ir::Cmp c = static_cast<ir::Cmp>(in.aux);
        const bool is_signed = c >= ir::Cmp::Slt;
        const std::string x = is_signed ? signed_view(a(0), t0) : a(0);
        const std::string y = is_signed ? signed_view(a(1), t0) : a(1);
        return sel(x + " " + ops[static_cast<size_t>(c)] + " " + y, "1u", "0u");
      }
      case Op::Select: return sel(a(0) + " != 0u", a(1), a(2));
      case Op::ZExt: return i64 ? "uint64_t(" + a(0) + ")" : a(0);
      case Op::SExt: {
        const Type t0 = inst(args[0]).type;
        if (t0 == Type::I1) return i64 ? "(0ull - uint64_t(" + a(0) + "))" : "(0u - " + a(0) + ")";
        return i64 ? "uint64_t(int64_t(int(" + a(0) + ")))" : a(0);
      }
      case Op::Trunc: return "uint(" + a(0) + ")";
      case Op::Hi32: return "uint(" + a(0) + " >> 32)";
      case Op::Pack64: return "(uint64_t(" + a(0) + ") | (uint64_t(" + a(1) + ") << 32))";
      case Op::Bitcast: return t == Type::F16 ? "(" + a(0) + " & 0xFFFFu)" : a(0);
      case Op::FAdd: return "vi_fadd(" + a(0) + ", " + a(1) + ")";
      case Op::FSub: return "vi_fsub(" + a(0) + ", " + a(1) + ")";
      case Op::FMul: return (t == Type::F16 ? "vi_fmul16(" : "vi_fmul(") + a(0) + ", " + a(1) + ")";
      case Op::Fma: return "vi_fma(" + a(0) + ", " + a(1) + ", " + a(2) + ")";
      case Op::FMin: return "vi_fminmax(" + a(0) + ", " + a(1) + ", false)";
      case Op::FMax: return "vi_fminmax(" + a(0) + ", " + a(1) + ", true)";
      case Op::FFloor: return "vi_ffloor(" + a(0) + ")";
      case Op::FNeg: return "(" + a(0) + (t == Type::F16 ? " ^ 0x8000u)" : " ^ 0x80000000u)");
      case Op::FAbs: return "(" + a(0) + (t == Type::F16 ? " & 0x7FFFu)" : " & 0x7FFFFFFFu)");
      case Op::CvtF32ToF16: return "vi_cvt_f16_f32(" + a(0) + ")";
      case Op::CvtF16ToF32: return "vi_cvt_f32_f16(" + a(0) + ")";
      case Op::CvtU32ToF32: return "vi_cvt_f32_u32(" + a(0) + ")";
      case Op::LaneBit: return "((" + a(0) + " >> WaveGetLaneIndex()) & 1u)";
      case Op::Ballot: return "WaveActiveBallot(vi_active(" + a(1) + ") && " + a(0) + " != 0u).x";
      case Op::ReadFirstLane: return "vi_readfirstlane(" + a(0) + ", " + a(1) + ")";
      case Op::Bpermute: return "vi_bpermute(" + a(0) + ", " + a(1) + ", " + a(2) + ")";
      case Op::Predicate: return sel("vi_active(" + a(0) + ")", a(1), a(2));
      case Op::LoadScalar: return "vi_sload(" + a(0) + ", " + hex32(in.pc) + ")";
      case Op::LoadGlobal:
        return "vi_gload(" + a(0) + ", " + fmt("%uu", in.aux) + ", " + a(1) + ", " + hex32(in.pc) + ")";
      case Op::AtomicAddGlobal:
        return "vi_gatomic_add(" + a(0) + ", " + a(1) + ", " + a(2) + ", " + hex32(in.pc) + ")";
      case Op::LoadLds: return "vi_lds_load(" + a(0) + ", " + a(1) + ", " + hex32(in.pc) + ")";
      default: return {};
    }
  }

  // ---- blocks
  void line(std::string& out, int indent, const std::string& text) const {
    out.append(static_cast<size_t>(indent) * 2, ' ');
    out += text;
    out += '\n';
  }

  // Copies the phi operands of `succ` for the edge from block `from` (a parallel copy: temporaries when a source is
  // itself one of the phis being assigned).
  void edge(std::string& out, int indent, uint32_t from, uint32_t succ) const {
    const ir::Block& s = k_.blocks[succ];
    const size_t slot = static_cast<size_t>(std::find(s.preds.begin(), s.preds.end(), from) - s.preds.begin());
    bool overlap = false;
    for (ValueId p : s.phis) {
      const ValueId src = inst(p).args[slot];
      overlap |= std::find(s.phis.begin(), s.phis.end(), src) != s.phis.end() && src != p;
    }
    for (size_t i = 0; i < s.phis.size(); ++i) {
      const ValueId p = s.phis[i];
      const ValueId src = inst(p).args[slot];
      if (src == p) continue;
      if (overlap) {
        line(out, indent, fmt("const %s vi_t%zu = %s;", hlsl_type(inst(p).type), i, ref(src).c_str()));
      } else {
        line(out, indent, ref(p) + " = " + salted(ref(src), p) + ";");
      }
    }
    if (overlap) {
      for (size_t i = 0; i < s.phis.size(); ++i) {
        const ValueId p = s.phis[i];
        if (inst(p).args[slot] != p) line(out, indent, ref(p) + " = " + salted(fmt("vi_t%zu", i), p) + ";");
      }
    }
    line(out, indent, fmt("vi_block = %uu;", succ));
  }

  // One case per segment of block bi. A segment that ends at s_barrier or before an LDS sync point stores where the
  // wave resumes and leaves the dispatcher with the wave's new state (the scheduler in entry() takes over).
  void emit_block(std::string& out, uint32_t bi) const {
    const ir::Block& b = k_.blocks[bi];
    const std::vector<Break>& breaks = breaks_[bi];
    const std::vector<uint32_t>& labels = labels_[bi];
    line(out, 3, fmt("case %uu: {  // bb%u [0x%llx, 0x%llx)", labels[0], bi, static_cast<unsigned long long>(b.pc),
                     static_cast<unsigned long long>(b.end_pc)));
    size_t seg = 0;
    uint64_t pc = ~uint64_t{0};
    auto leave = [&](const char* state, const char* why, uint64_t at) {
      line(out, 4, fmt("vi_block = %uu;", labels[seg + 1]));
      line(out, 4, std::string("vi_state = ") + state + ";");
      line(out, 4, "break;");
      line(out, 3, "}");
      ++seg;
      line(out, 3, fmt("case %uu: {  // bb%u, %s 0x%llx", labels[seg], bi, why, static_cast<unsigned long long>(at)));
      pc = ~uint64_t{0};
    };
    for (size_t i = 0; i < b.body.size(); ++i) {
      const ValueId v = b.body[i];
      const Inst& in = inst(v);
      if (seg < breaks.size() && !breaks[seg].barrier && breaks[seg].index == i) {
        // Another lane of this wave may access the same LDS bytes: order the two accesses by a group sync.
        leave("VI_AT_SYNC", "after the LDS sync point before", in.pc);
      }
      if (inlined(in)) continue;
      if (in.pc != pc && !ir::is_terminator(in.op)) {
        pc = in.pc;
        line(out, 4, fmt("// 0x%llx", static_cast<unsigned long long>(pc)));
      }
      const auto a = [&](size_t n) { return ref(in.args[n]); };
      switch (in.op) {
        case Op::StoreGlobal:
          line(out, 4, "vi_gstore(" + a(0) + ", " + a(1) + ", " + fmt("%uu", in.aux) + ", " + a(2) + ", " +
                           hex32(in.pc) + ");");
          continue;
        case Op::StoreLds:
          line(out, 4, "vi_lds_store(" + a(0) + ", " + a(1) + ", " + a(2) + ", " + hex32(in.pc) + ");");
          continue;
        // s_barrier: the scheduler's sync is AllMemoryBarrierWithGroupSync - the interpreter completes every memory
        // operation before the next one, so all memory (not only groupshared) is ordered at the barrier.
        case Op::Barrier:
          leave("VI_AT_BARRIER", "after s_barrier at", in.pc);
          continue;
        case Op::End:
          line(out, 4, "vi_state = VI_ENDED;");
          line(out, 4, "break;");
          continue;
        case Op::Br:
          edge(out, 4, bi, b.succs[0]);
          line(out, 4, "break;");
          continue;
        case Op::CondBr: {
          const bool phis = !k_.blocks[b.succs[0]].phis.empty() || !k_.blocks[b.succs[1]].phis.empty();
          if (!phis) {
            line(out, 4, fmt("vi_block = %s != 0u ? %uu : %uu;", a(0).c_str(), b.succs[0], b.succs[1]));
          } else {
            line(out, 4, "if (" + a(0) + " != 0u) {");
            edge(out, 5, bi, b.succs[0]);
            line(out, 4, "} else {");
            edge(out, 5, bi, b.succs[1]);
            line(out, 4, "}");
          }
          line(out, 4, "break;");
          continue;
        }
        default: break;
      }
      const std::string value = rhs(in);
      if (global_[v]) {
        line(out, 4, ref(v) + " = " + salted(value, v) + ";");
      } else {
        line(out, 4, std::string(hlsl_type(in.type)) + " " + ref(v) + " = " + value + ";");
      }
    }
    line(out, 3, "}");
  }

  // ---- shader text
  std::string float_mode() const {
    const ir::KernelInfo& i = k_.info;
    const bool src32 = i.denorm_mode_32 == 0 || i.denorm_mode_32 == 2;
    const bool dst32 = i.denorm_mode_32 == 0 || i.denorm_mode_32 == 1;
    const bool src16 = i.denorm_mode_16_64 == 0 || i.denorm_mode_16_64 == 2;
    const bool dst16 = i.denorm_mode_16_64 == 0 || i.denorm_mode_16_64 == 1;
    auto b = [](bool x) { return x ? "true" : "false"; };
    std::string s;
    if ((helpers_ & (1u << kFloat32Mode)) != 0) {
      s += fmt("\n// FLOAT_DENORM_MODE_32 = %u (COMPUTE_PGM_RSRC1 17:16): 0 flush in+out, 1 out, 2 in, 3 none.\n",
               unsigned{i.denorm_mode_32});
      s += fmt("static const bool VI_FLUSH_IN32 = %s;\nstatic const bool VI_FLUSH_OUT32 = %s;\n", b(src32), b(dst32));
      s += "uint vi_flush32(uint b) { return (b & 0x7F800000u) == 0u ? b & 0x80000000u : b; }\n"
           "uint vi_f32_in(uint b) { return VI_FLUSH_IN32 ? vi_flush32(b) : b; }\n"
           "uint vi_f32_out(uint b) { return VI_FLUSH_OUT32 ? vi_flush32(b) : b; }\n";
    }
    if ((helpers_ & (1u << kFloat16Mode)) != 0) {
      s += fmt("\n// FLOAT_DENORM_MODE_16_64 = %u (COMPUTE_PGM_RSRC1 19:18).\n", unsigned{i.denorm_mode_16_64});
      s += fmt("static const bool VI_FLUSH_IN16 = %s;\nstatic const bool VI_FLUSH_OUT16 = %s;\n", b(src16), b(dst16));
      s += "uint vi_flush16(uint b) { return (b & 0x7C00u) == 0u ? b & 0x8000u : b; }\n"
           "uint vi_f16_in(uint b) { return VI_FLUSH_IN16 ? vi_flush16(b) : b; }\n"
           "uint vi_f16_out(uint b) { return VI_FLUSH_OUT16 ? vi_flush16(b) : b; }\n";
    }
    if ((helpers_ & (1u << kFMinMax)) != 0) {
      s += fmt("static const bool VI_IEEE = %s;  // COMPUTE_PGM_RSRC1 ENABLE_IEEE_MODE (bit 23)\n", b(i.ieee_mode));
    }
    return s;
  }

  std::string lds_helpers() const {
    if (lds_words_ == 0) {
      return "\n// The kernel declares no LDS: every LDS access is out of bounds.\n"
             "uint vi_lds_load(uint addr, uint exec, uint pc) {\n"
             "  if (vi_active(exec)) vi_fault_at((addr & 3u) != 0u ? 4u : 5u, pc, WaveGetLaneIndex(), addr);\n"
             "  return 0u;\n}\n"
             "void vi_lds_store(uint addr, uint v, uint exec, uint pc) {\n"
             "  if (vi_active(exec)) vi_fault_at((addr & 3u) != 0u ? 4u : 5u, pc, WaveGetLaneIndex(), addr);\n}\n";
    }
    return "\nbool vi_lds_ok(uint addr, uint pc) {\n"
           "  if ((addr & 3u) != 0u) {\n    vi_fault_at(4u, pc, WaveGetLaneIndex(), addr);\n    return false;\n  }\n"
           "  if (addr >= VI_LDS_BYTES || VI_LDS_BYTES - addr < 4u) {\n"
           "    vi_fault_at(5u, pc, WaveGetLaneIndex(), addr);\n"
           "    return false;\n  }\n  return true;\n}\n"
           "uint vi_lds_load(uint addr, uint exec, uint pc) {\n"
           "  if (!vi_active(exec) || !vi_lds_ok(addr, pc)) return 0u;\n  return vi_lds[addr >> 2];\n}\n"
           "void vi_lds_store(uint addr, uint v, uint exec, uint pc) {\n"
           "  if (vi_active(exec) && vi_lds_ok(addr, pc)) vi_lds[addr >> 2] = v;\n}\n";
  }

  std::string prelude(const Shader& sh) const {
    const ir::KernelInfo& i = k_.info;
    const auto& wg = o_.workgroup_size;
    std::string s;
    s += "// " + printable(i.name) +
         ": RDNA2 gfx1030 wave32 kernel translated by vi_gpu_xlat (b2_backend). Generated; do not edit.\n";
    s += fmt("// Work-group %ux%ux%u = %u work-items in %u wave(s) of 32; LDS %u bytes; %s; f32 denormals: %s.\n",
             wg[0], wg[1], wg[2], items_, threads_ / kWave, lds_bytes_, sh.profile.c_str(), sh.denorm.c_str());
    s += fmt("#define VI_ROOT_SIGNATURE \"%s\"\n\n", abi::kRootSignature);
    s += "struct ViLaunch {\n"
         "  uint arena_base_lo;\n  uint arena_base_hi;\n  uint arena_size;\n"
         "  uint kernarg_base_lo;\n  uint kernarg_base_hi;\n  uint kernarg_size;\n"
         "  uint max_steps;\n  uint zero;  // always 0: the salt of the loop-carried variables\n};\n"
         "ConstantBuffer<ViLaunch> vi_launch : register(b0);\n"
         "ByteAddressBuffer vi_kernarg : register(t0);\n"
         "RWByteAddressBuffer vi_arena : register(u0);\n"
         "RWByteAddressBuffer vi_fault : register(u1);\n\n";
    s += fmt("static const uint VI_WG_X = %uu;\nstatic const uint VI_WG_Y = %uu;\nstatic const uint VI_ITEMS = %uu;\n",
             wg[0], wg[1], items_);
    s += "static const uint VI_NO_LANE = 0xFFFFFFFFu;\n";
    s += "// Wave states of the scheduler (hlsl_emitter.h): runnable, at s_barrier, at an LDS sync point, ended.\n"
         "static const uint VI_RUN = 0u;\nstatic const uint VI_AT_BARRIER = 1u;\nstatic const uint VI_AT_SYNC = 2u;\n"
         "static const uint VI_ENDED = 3u;\n";
    if (o_.salt_loop_carried) {
      s += "// Run-time zero, distinct per loop-carried variable n: see the salts in hlsl_emitter.h.\n"
           "#define VI_SALT(n) (vi_zero & (0x80000000u | (n)))\n";
    }
    s += "groupshared uint vi_wave_counter;\n";
    s += "// Scheduler slots, one per phase in rotation: bit 0 a wave is live, bit 1 a wave is at an LDS sync point.\n"
         "groupshared uint vi_sched[3];\n";
    if (lds_words_ != 0) {
      s += fmt("static const uint VI_LDS_BYTES = %uu;\ngroupshared uint vi_lds[%u];\n", lds_bytes_, lds_words_);
    }
    s += "static uint vi_wave;\nstatic uint3 vi_group;\n\n";
    s += "bool vi_active(uint exec) { return ((exec >> WaveGetLaneIndex()) & 1u) != 0u; }\n\n"
         "// Fault record (hlsl_emitter.h abi): the first fault of the dispatch wins.\n"
         "void vi_fault_at(uint kind, uint pc, uint lane, uint64_t addr) {\n"
         "  uint first;\n"
         "  vi_fault.InterlockedCompareExchange(0u, 0u, kind, first);\n"
         "  if (first == 0u) {\n"
         "    vi_fault.Store4(4u, uint4(pc, lane, uint(addr), uint(addr >> 32)));\n"
         "    vi_fault.Store4(20u, uint4(vi_wave, vi_group.x, vi_group.y, vi_group.z));\n"
         "  }\n}\n";
    s += float_mode();
    const std::pair<Helper, const char*> texts[] = {
        {kF16Bits, kF16BitsText}, {kNan32, kNan32Text}, {kNan16, kNan16Text}, {kFAdd, kFAddText},
        {kFSub, kFSubText}, {kFMul, kFMulText}, {kFFloor, kFFloorText}, {kCvtF32U32, kCvtF32U32Text},
        {kFMinMax, kFMinMaxText}, {kFma, kFmaText},
        {kCvtF32F16, kCvtF32F16Text}, {kCvtF16F32, kCvtF16F32Text}, {kFMul16, kFMul16Text}, {kBfe, kBfeText},
        {kReadFirstLane, kReadFirstLaneText},
        {kBpermute, o_.bpermute == BpermuteLowering::ReadLaneAt ? kBpermuteReadLaneAtText : kBpermuteLoopText},
        {kArena, kArenaText}, {kGlobalLoad, kGlobalLoadText}, {kGlobalStore, kGlobalStoreText},
        {kGlobalAtomicAdd, kGlobalAtomicAddText}, {kScalarLoad, kScalarLoadText}};
    for (const auto& [h, text] : texts) {
      if ((helpers_ & (1u << h)) != 0) s += text;
    }
    if ((helpers_ & (1u << kLds)) != 0) s += lds_helpers();
    return s + "\n";
  }

  std::string entry(const Shader& sh, const std::string& body) const {
    std::string s;
    if (sh.profile == "cs_6_10") s += fmt("[GroupSharedLimit(%u)]\n", sh.groupshared_bytes);
    s += "[RootSignature(VI_ROOT_SIGNATURE)]\n[WaveSize(32)]\n";
    s += fmt("[numthreads(%u, 1, 1)]\n", threads_);
    s += "void main(uint3 vi_group_id : SV_GroupID, uint vi_index : SV_GroupIndex) {\n";
    s += "  if (vi_index == 0u) {\n"
         "    vi_wave_counter = 0u;\n"
         "    vi_sched[0] = 0u;\n"
         "    vi_sched[1] = 0u;\n"
         "    vi_sched[2] = 0u;\n"
         "  }\n";
    if (lds_words_ != 0) {
      s += fmt("  for (uint i = vi_index; i < %uu; i += %uu) vi_lds[i] = 0u;\n", lds_words_, threads_);
    }
    s += "  GroupMemoryBarrierWithGroupSync();\n"
         "  uint vi_slot = 0u;\n"
         "  if (WaveIsFirstLane()) InterlockedAdd(vi_wave_counter, 1u, vi_slot);\n"
         "  vi_wave = WaveReadLaneFirst(vi_slot);\n"
         "  vi_group = vi_group_id;\n"
         "  if (WaveGetLaneCount() != 32u || WaveActiveCountBits(true) != 32u) vi_fault_at(7u, 0u, VI_NO_LANE, 0ull);\n"
         "  const uint vi_item = vi_wave * 32u + WaveGetLaneIndex();  // RDNA2 work-item: 32 per wave, x fastest\n"
         "  const bool vi_real = vi_item < VI_ITEMS;\n"
         "  const uint vi_launch_exec = WaveActiveBallot(vi_real).x;\n"
         "  const uint3 vi_local = vi_real ? uint3(vi_item % VI_WG_X, vi_item / VI_WG_X % VI_WG_Y, "
         "vi_item / (VI_WG_X * VI_WG_Y)) : uint3(0u, 0u, 0u);\n";
    if (o_.salt_loop_carried) s += "  const uint vi_zero = vi_launch.zero;\n";
    // Function-scope values: uint, then uint64_t, eight per line.
    for (const bool wide : {false, true}) {
      std::vector<std::string> names;
      for (const ir::Block& b : k_.blocks) {
        for (const std::vector<ValueId>* list : {&b.phis, &b.body}) {
          for (ValueId v : *list) {
            if (global_[v] && (inst(v).type == Type::I64) == wide) names.push_back(ref(v));
          }
        }
      }
      for (size_t i = 0; i < names.size(); i += 8) {
        std::string l = wide ? "  uint64_t " : "  uint ";
        for (size_t j = i; j < std::min(names.size(), i + 8); ++j) {
          l += (j == i ? "" : ", ") + names[j] + (wide ? " = 0ull" : " = 0u");
        }
        s += l + ";\n";
      }
    }
    s += fmt("  uint vi_block = %uu;\n", k_.entry);
    s += "  uint vi_steps = 0u;\n"
         "  uint vi_state = VI_RUN;\n"
         "  uint vi_phase = 0u;\n"
         "  // Scheduler: every thread of the group runs this loop to the end, so its one barrier is in group-uniform\n"
         "  // control flow; the dispatcher inside never syncs (hlsl_emitter.h).\n"
         "  [loop] while (true) {\n"
         "    if (vi_state == VI_RUN) {\n"
         "      [loop] while (true) {\n"
         "        switch (WaveReadLaneFirst(vi_block)) {\n";
    // The dispatcher's cases, indented two more levels than emit_block writes them.
    for (size_t pos = 0; pos < body.size();) {
      const size_t nl = body.find('\n', pos);
      s += "    " + body.substr(pos, nl - pos + 1);
      pos = nl + 1;
    }
    s += "          default:\n"
         "            vi_state = VI_ENDED;\n"
         "            break;\n"
         "        }\n"
         "        if (vi_state == VI_ENDED) break;\n"
         "        if (++vi_steps > vi_launch.max_steps) {\n"
         "          vi_fault_at(6u, 0u, VI_NO_LANE, vi_block);\n"
         "          vi_state = VI_ENDED;\n"
         "          break;\n"
         "        }\n"
         "        if (vi_state != VI_RUN) break;\n"
         "      }\n"
         "    }\n"
         "    if (vi_state != VI_ENDED && WaveIsFirstLane()) {\n"
         "      InterlockedOr(vi_sched[vi_phase % 3u], vi_state == VI_AT_SYNC ? 3u : 1u);\n"
         "    }\n"
         "    AllMemoryBarrierWithGroupSync();\n"
         "    const uint vi_phase_state = vi_sched[vi_phase % 3u];  // the same value in every thread of the group\n"
         "    if (vi_index == 0u) vi_sched[(vi_phase + 2u) % 3u] = 0u;  // read last phase, next written 2 phases on\n"
         "    vi_phase += 1u;\n"
         "    if ((vi_phase_state & 1u) == 0u) return;  // every wave has ended\n"
         "    if (vi_state == VI_AT_SYNC || (vi_state == VI_AT_BARRIER && (vi_phase_state & 2u) == 0u)) {\n"
         "      vi_state = VI_RUN;\n"
         "    }\n"
         "  }\n"
         "}\n";
    return s;
  }

  const ir::Kernel& k_;
  const EmitOptions& o_;
  std::vector<uint32_t> name_;
  std::vector<uint8_t> global_;
  uint32_t helpers_ = 0;
  uint32_t items_ = 0;
  uint32_t threads_ = 0;
  uint32_t lds_bytes_ = 0;
  uint32_t lds_words_ = 0;
  uint32_t gs_bytes_ = 0;
  std::vector<std::vector<Break>> breaks_;    // per block
  std::vector<std::vector<uint32_t>> labels_;  // per block: the case label of each segment
  std::vector<uint32_t> seg_;                  // per value: the case label of its segment
  uint32_t barrier_points_ = 0;
  uint32_t sync_points_ = 0;
};

}  // namespace

std::expected<void, Error> check_translatable(const code_object::Kernel& k) {
  auto code = decode_stream(k.code, k.code_vaddr);
  if (!code) return std::unexpected(Error{"decode: " + code.error().message, code.error().pc});
  for (const Instruction& in : *code) {
    if (in.family != isa::Family::DS || (in.flags & isa::inst_flag::Atomic) == 0) continue;
    for (size_t i = 0; i < in.nops; ++i) {
      if (in.ops[i].type == isa::OperandTypeId::OPR_DSMEM && in.ops[i].size_bits == 64) {
        return std::unexpected(Error{std::string(in.name) +
                                         ": 64-bit LDS atomics are not supported (AtomicInt64OnGroupSharedSupported = "
                                         "false, config/hardware_profile.json:1127)",
                                     in.pc});
      }
    }
  }
  return {};
}

std::expected<Shader, Error> emit(const ir::Kernel& k, const EmitOptions& options) {
  return Emitter(k, options).run();
}

std::expected<Shader, Error> translate(const code_object::CodeObject& co, const code_object::Kernel& k,
                                       const EmitOptions& options) {
  if (auto r = check_translatable(k); !r) return std::unexpected(r.error());
  auto kernel = ir::translate(co, k);
  if (!kernel) return std::unexpected(Error{kernel.error().message, kernel.error().pc});
  return emit(*kernel, options);
}

}  // namespace vi::gpu_xlat::hlsl
