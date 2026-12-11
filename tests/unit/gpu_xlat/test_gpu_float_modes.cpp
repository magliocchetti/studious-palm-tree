// test_gpu_float_modes: the float lowering of the translated shaders (hlsl_emitter.cpp helpers) against the B2
// interpreter on the values the corpus generators never produce (they emit normal floats only): signed zeros,
// denormals, infinities, quiet and signalling NaNs, binary16 halfway and overflow cases, u32 values that round, and
// FMAs whose binary64 sum lands on a binary32 halfway point (the round-to-odd case of vi_fma). Every float mode the
// emitter distinguishes - FLOAT_DENORM_MODE_32 / _16_64 = 3, 0, 1, 2 and IEEE mode on / off - gets its own shader.
// Results must be bit-identical, NaNs included: D3D leaves the bits of a NaN result open, so the emitted helpers and
// the interpreter both apply the B2 NaN rule of ir.h (first NaN operand quieted, else 0xFFC00000 / 0xFE00) to add,
// sub, mul, fma, floor and the binary16 mul; min / max follow the ISA pseudo-code and the conversions fixed bit rules.
// (Measured without the rule: about 367 of these results per mode were NaNs whose bits differed between the GPU and
// the interpreter.)
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "vi/core/test.h"
#include "vi/gpu_xlat/hlsl_emitter.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

#if VI_GPU_XLAT_HAVE_GPU
#include "vi/core/d3d12_agility.h"
#include "vi/gpu_xlat/dispatch.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::gpu_xlat;
using ir::Op;
using ir::Type;
using ir::ValueId;

namespace {

constexpr uint32_t kWorkgroup = 64;
constexpr uint32_t kSlots = 16;  // output dwords per work-item (kOps used)

enum Result : uint32_t { kAdd, kSub, kMul, kFma, kMin, kMax, kFloor, kCvtU32, kCvtF16, kCvtF32, kMul16, kOps };
constexpr const char* kNames[kOps] = {"fadd", "fsub", "fmul", "fma", "fmin", "fmax", "ffloor", "cvt.f32.u32",
                                      "cvt.f16.f32", "cvt.f32.f16", "fmul.f16"};
// Operations whose NaN result the B2 NaN rule decides, and whether their result is binary16.
constexpr bool kNanRule[kOps] = {true, true, true, true, false, false, true, false, false, false, true};
constexpr bool kHalf[kOps] = {false, false, false, false, false, false, false, false, true, false, true};

struct Mode {
  uint8_t denorm32;
  uint8_t denorm16;
  bool ieee;
};

class KernelBuilder {
 public:
  explicit KernelBuilder(const Mode& m) {
    k_.info.name = "float_modes";
    k_.info.kernarg_size = 32;
    k_.info.max_flat_workgroup_size = 256;
    k_.info.kernarg_segment_ptr = true;
    k_.info.denorm_mode_32 = m.denorm32;
    k_.info.denorm_mode_16_64 = m.denorm16;
    k_.info.ieee_mode = m.ieee;
    k_.blocks.resize(1);
  }
  ValueId add(Op op, Type t, std::vector<ValueId> args = {}, uint64_t imm = 0, uint32_t aux = 0) {
    ir::Inst in;
    in.op = op;
    in.type = t;
    in.args = std::move(args);
    in.imm = imm;
    in.aux = aux;
    in.pc = 4 * k_.insts.size();
    k_.insts.push_back(std::move(in));
    const ValueId id = static_cast<ValueId>(k_.insts.size() - 1);
    k_.blocks[0].body.push_back(id);
    return id;
  }
  ValueId c32(uint32_t v) { return add(Op::Const, Type::I32, {}, v); }
  ValueId c64(uint64_t v) { return add(Op::Const, Type::I64, {}, v); }
  ir::Kernel finish() {
    add(Op::End, Type::None);
    ir::analyze_uniformity(k_);
    return std::move(k_);
  }

 private:
  ir::Kernel k_;
};

// Kernarg: out, a, b, c VAs. Work-item gid reads a[gid], b[gid], c[gid] and writes the kOps results to
// out[gid * kSlots ...]; the binary16 operands are the high halves of a and b.
ir::Kernel float_kernel(const Mode& m) {
  KernelBuilder b(m);
  auto input = [&](ir::InputKind kind, uint64_t component, Type t) {
    return b.add(Op::Input, t, {}, component, static_cast<uint32_t>(kind));
  };
  const ValueId kp = b.add(Op::Pack64, Type::I64, {input(ir::InputKind::KernargSegmentPtr, 0, Type::I32),
                                                   input(ir::InputKind::KernargSegmentPtr, 1, Type::I32)});
  auto sload = [&](uint64_t offset) {
    return b.add(Op::LoadScalar, Type::I32, {b.add(Op::Add, Type::I64, {kp, b.c64(offset)})}, 0, 4);
  };
  auto va = [&](uint64_t offset) { return b.add(Op::Pack64, Type::I64, {sload(offset), sload(offset + 4)}); };
  const ValueId out = va(0), pa = va(8), pb = va(16), pc = va(24);
  const ValueId local = input(ir::InputKind::WorkitemId, 0, Type::I32);
  const ValueId group = input(ir::InputKind::WorkgroupId, 0, Type::I32);
  const ValueId launch = input(ir::InputKind::LaunchExec, 0, Type::LaneMask32);
  const ValueId gid = b.add(Op::Add, Type::I32, {b.add(Op::Mul, Type::I32, {group, b.c32(kWorkgroup)}), local});
  auto at = [&](ValueId base, uint32_t scale_log2, uint64_t offset) {
    const ValueId byte = b.add(Op::ZExt, Type::I64, {b.add(Op::Shl, Type::I32, {gid, b.c32(scale_log2)})});
    return b.add(Op::Add, Type::I64, {b.add(Op::Add, Type::I64, {base, byte}), b.c64(offset)});
  };
  auto load = [&](ValueId base) { return b.add(Op::LoadGlobal, Type::I32, {at(base, 2, 0), launch}, 0, 4); };
  const ValueId a = load(pa), bb = load(pb), c = load(pc);
  const ValueId fa = b.add(Op::Bitcast, Type::F32, {a});
  const ValueId fb = b.add(Op::Bitcast, Type::F32, {bb});
  const ValueId fc = b.add(Op::Bitcast, Type::F32, {c});
  const ValueId ha = b.add(Op::Bitcast, Type::F16, {b.add(Op::LShr, Type::I32, {a, b.c32(16)})});
  const ValueId hb = b.add(Op::Bitcast, Type::F16, {b.add(Op::LShr, Type::I32, {bb, b.c32(16)})});
  auto bits = [&](ValueId f) { return b.add(Op::Bitcast, Type::I32, {f}); };
  std::array<ValueId, kOps> r{};
  r[kAdd] = bits(b.add(Op::FAdd, Type::F32, {fa, fb}));
  r[kSub] = bits(b.add(Op::FSub, Type::F32, {fa, fb}));
  r[kMul] = bits(b.add(Op::FMul, Type::F32, {fa, fb}));
  r[kFma] = bits(b.add(Op::Fma, Type::F32, {fa, fb, fc}));
  r[kMin] = bits(b.add(Op::FMin, Type::F32, {fa, fb}));
  r[kMax] = bits(b.add(Op::FMax, Type::F32, {fa, fb}));
  r[kFloor] = bits(b.add(Op::FFloor, Type::F32, {fa}));
  r[kCvtU32] = bits(b.add(Op::CvtU32ToF32, Type::F32, {a}));
  r[kCvtF16] = bits(b.add(Op::CvtF32ToF16, Type::F16, {fa}));
  r[kCvtF32] = bits(b.add(Op::CvtF16ToF32, Type::F32, {ha}));
  r[kMul16] = bits(b.add(Op::FMul, Type::F16, {ha, hb}));
  for (uint32_t i = 0; i < kOps; ++i) {
    b.add(Op::StoreGlobal, Type::None, {at(out, 6, 4 * i), r[i], launch}, 0, 4);  // kSlots * 4 = 1 << 6 bytes
  }
  return b.finish();
}

// binary32 patterns; the high halves double as binary16 operands (0x7C00 inf, 0x7E00 / 0x7C01 NaNs, 0x03FF / 0x0001
// denormals, 0x0400 smallest normal, ...).
constexpr uint32_t kSpecial[] = {
    0x00000000u, 0x80000000u, 0x00000001u, 0x80000001u, 0x007FFFFFu, 0x807FFFFFu, 0x00800000u, 0x80800000u,
    0x00400000u, 0x3F800000u, 0xBF800000u, 0x3F000000u, 0x3F800800u, 0xBF800800u, 0x7F7FFFFFu, 0xFF7FFFFFu,
    0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F800001u, 0xFFC00123u, 0xFF800002u, 0x477FF000u, 0x477FE000u,
    0x477FEFFFu, 0x33000000u, 0x33000001u, 0x387FC000u, 0x38800000u, 0x01000001u, 0x01000003u, 0xFFFFFFFFu,
    0x4B7FFFFFu, 0x7C000000u, 0xFC000000u, 0x7E000000u, 0x7C010000u, 0x03FF0000u, 0x00010000u, 0x04000000u,
    0x3C000000u, 0xBC000000u, 0x40490FDBu, 0xC0490FDBu};
constexpr size_t kNumSpecial = sizeof kSpecial / sizeof kSpecial[0];

struct Inputs {
  std::vector<uint32_t> a, b, c;
};

// Every (a, b) pair of kSpecial with a cycling c, then FMAs whose exact a * b is halfway between two binary32 values
// ((1 + 2^-12)^2 = 1 + 2^-11 + 2^-24) and c (+-2^-80, +-1 ulp-scale denormals) decides the rounding direction.
Inputs make_inputs() {
  Inputs in;
  for (size_t i = 0; i < kNumSpecial * kNumSpecial; ++i) {
    in.a.push_back(kSpecial[i % kNumSpecial]);
    in.b.push_back(kSpecial[i / kNumSpecial]);
    in.c.push_back(kSpecial[(i * 5 + 1) % kNumSpecial]);
  }
  const uint32_t halfway[][3] = {{0x3F800800u, 0x3F800800u, 0x17800000u}, {0x3F800800u, 0x3F800800u, 0x97800000u},
                                 {0xBF800800u, 0x3F800800u, 0x97800000u}, {0xBF800800u, 0x3F800800u, 0x17800000u},
                                 {0x3F800800u, 0x3F800800u, 0x00000001u}, {0x3F800800u, 0x3F800800u, 0x80000001u},
                                 {0x00800000u, 0x3F000000u, 0x80000001u}, {0x00800001u, 0x3EFFFFFFu, 0x00000000u}};
  for (const auto& t : halfway) {
    in.a.push_back(t[0]);
    in.b.push_back(t[1]);
    in.c.push_back(t[2]);
  }
  for (size_t i = 0; in.a.size() % kWorkgroup != 0; ++i) {  // whole work-groups: every work-item is real
    in.a.push_back(kSpecial[i % kNumSpecial]);
    in.b.push_back(kSpecial[(i + 7) % kNumSpecial]);
    in.c.push_back(kSpecial[(i + 3) % kNumSpecial]);
  }
  return in;
}

std::vector<uint8_t> bytes_of(const std::vector<uint32_t>& v) {
  std::vector<uint8_t> out(v.size() * 4);
  std::memcpy(out.data(), v.data(), out.size());
  return out;
}

std::vector<uint8_t> kernarg(const std::array<uint64_t, 4>& vas) {
  std::vector<uint8_t> k(interp::kKernargPadding, 0);
  std::memcpy(k.data(), vas.data(), sizeof vas);
  return k;
}

bool is_nan(uint32_t v, bool half) {
  const uint32_t exponent = half ? 0x7C00u : 0x7F800000u;
  return (v & exponent) == exponent && (v & (half ? 0x3FFu : 0x7FFFFFu)) != 0;
}

std::unique_ptr<vi::gpu::Device> device_or_skip() {
  try {
    return vi::gpu::Device::create();
  } catch (const vi::gpu::NoAdapterError& e) {
    VI_SKIP(std::string("no hardware D3D12 adapter: ") + e.what());
  }
}

}  // namespace

VI_TEST(gpu_float_modes_match_interpreter) {
  auto dev = device_or_skip();
  const dispatch::Executor ex(*dev);
  const Inputs in = make_inputs();
  const uint32_t items = static_cast<uint32_t>(in.a.size());
  const uint32_t groups = items / kWorkgroup;
  size_t total_bad = 0;
  for (const Mode& m : {Mode{3, 3, true}, Mode{0, 0, true}, Mode{1, 1, false}, Mode{2, 2, true}, Mode{3, 0, false}}) {
    const ir::Kernel k = float_kernel(m);
    const auto verified = ir::verify(k);
    if (!verified) std::fprintf(stderr, "    verify: %s\n", verified.error().c_str());
    VI_REQUIRE(verified.has_value());

    std::vector<uint8_t> a = bytes_of(in.a), b = bytes_of(in.b), c = bytes_of(in.c);
    std::vector<uint8_t> want(size_t{items} * kSlots * 4, 0);
    interp::Memory mem;
    const std::array<uint64_t, 4> host_vas{mem.map(want), mem.map(a), mem.map(b), mem.map(c)};
    std::vector<uint8_t> host_args = kernarg(host_vas);
    auto r = interp::run(k, {.grid = {groups, 1, 1}, .workgroup_size = {kWorkgroup, 1, 1}}, mem, mem.map(host_args));
    if (!r) std::fprintf(stderr, "    interpreter: %s\n", r.error().message.c_str());
    VI_REQUIRE(r.has_value());

    auto sh = hlsl::emit(k, ex.emit_options({kWorkgroup, 1, 1}));
    if (!sh) std::fprintf(stderr, "    %s\n", sh.error().message.c_str());
    VI_REQUIRE(sh.has_value());
    auto dxil = hlsl::compile(*sh);
    if (!dxil) std::fprintf(stderr, "    %s\n", dxil.error().c_str());
    VI_REQUIRE(dxil.has_value());
    auto prog = ex.load(*sh, *dxil);
    if (!prog) std::fprintf(stderr, "    %s\n", dispatch::describe(prog.error()).c_str());
    VI_REQUIRE(prog.has_value());
    std::vector<uint8_t> got(want.size(), 0);
    const size_t sizes[] = {got.size(), a.size(), b.size(), c.size()};
    const std::vector<uint64_t> offsets = dispatch::arena_layout(sizes);
    std::array<uint64_t, 4> gpu_vas{};
    for (size_t i = 0; i < 4; ++i) gpu_vas[i] = dispatch::kArenaBase + offsets[i];
    std::vector<std::span<uint8_t>> buffers{got, a, b, c};
    auto run = ex.run(*prog, {groups, 1, 1}, kernarg(gpu_vas), buffers);
    if (!run) std::fprintf(stderr, "    %s\n", dispatch::describe(run.error()).c_str());
    VI_REQUIRE(run.has_value());

    std::array<size_t, kOps> bad{};
    size_t nan_results = 0;
    for (uint32_t item = 0; item < items; ++item) {
      for (uint32_t op = 0; op < kOps; ++op) {
        uint32_t w, g;
        std::memcpy(&w, want.data() + (size_t{item} * kSlots + op) * 4, 4);
        std::memcpy(&g, got.data() + (size_t{item} * kSlots + op) * 4, 4);
        if (kNanRule[op] && is_nan(w, kHalf[op])) ++nan_results;
        if (w == g) continue;
        if (bad[op]++ < 3) {
          std::fprintf(stderr, "    mode %u/%u ieee %d %s(0x%08X, 0x%08X, 0x%08X): interpreter 0x%08X GPU 0x%08X\n",
                       m.denorm32, m.denorm16, m.ieee, kNames[op], in.a[item], in.b[item], in.c[item], w, g);
        }
      }
    }
    size_t mode_bad = 0;
    for (size_t n : bad) mode_bad += n;
    std::printf("    denorm mode 32 = %u, 16/64 = %u, IEEE %s (%s): %u work-items x %u ops, %zu mismatch(es), "
                "%zu NaN result(s) of the NaN rule, all bit-checked\n",
                m.denorm32, m.denorm16, m.ieee ? "on " : "off", sh->denorm.c_str(), items, kOps, mode_bad,
                nan_results);
    VI_CHECK(nan_results > 0);  // the inputs do reach the NaN rule
    total_bad += mode_bad;
  }
  VI_CHECK_EQ(total_bad, size_t{0});
  VI_CHECK_EQ(dev->validation_error_count(), 0u);  // 0 unless VI_D3D12_DEBUG / VI_D3D12_GBV enable the debug layer
}

#else

VI_TEST(gpu_float_modes_match_interpreter) { VI_SKIP("vi_gpu_xlat was built without vi_gpu"); }

#endif
