// test_gpu_wave_ops: the cross-lane operations of the translated shaders on the device - ballot, readfirstlane and
// ds_bpermute (with the lane-bit and predicated-write idioms around them) - under full, divergent, single-lane and
// empty EXEC and with a partially filled last wave, against the B2 interpreter, for both bpermute lowerings
// (hlsl::BpermuteLowering). The kernel is IR built here, so EXEC patterns no compiler would produce are covered; the
// corpus kernels k10_wave_builtins and k11_bpermute run with both lowerings as well. The test records which lowering
// the backend uses by default and fails if that one does not match the interpreter on this device.
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/hlsl_emitter.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

#if VI_GPU_XLAT_HAVE_GPU
#include "vi/core/d3d12_agility.h"
#include "vi/gpu_xlat/dispatch.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;
using ir::Op;
using ir::Type;
using ir::ValueId;

namespace {

constexpr uint32_t kGroups = 3;

// One-block IR kernel, built instruction by instruction.
class KernelBuilder {
 public:
  explicit KernelBuilder(const char* name) {
    k_.info.name = name;
    k_.info.kernarg_size = 20;
    k_.info.max_flat_workgroup_size = 256;
    k_.info.kernarg_segment_ptr = true;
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
  ValueId input(ir::InputKind kind, uint64_t component, Type t) {
    return add(Op::Input, t, {}, component, static_cast<uint32_t>(kind));
  }
  ir::Kernel finish() {
    add(Op::End, Type::None);
    ir::analyze_uniformity(k_);
    return std::move(k_);
  }

 private:
  ir::Kernel k_;
};

// Per work-item (gid = group * wg + local id) it stores four dwords: ballot(data & 0xFF < 0x80, E), readfirstlane(data,
// E), the bpermute of (data ^ local << 24) by byte index `data` written under E (other lanes keep 0xDEADBEEF), and
// bit `lane` of the ballot - where E = launch EXEC & the kernarg mask. Kernarg: out VA, in VA, mask.
ir::Kernel wave_ops_kernel(uint32_t workgroup_x) {
  KernelBuilder b("wave_ops");
  const ValueId kp = b.add(Op::Pack64, Type::I64, {b.input(ir::InputKind::KernargSegmentPtr, 0, Type::I32),
                                                    b.input(ir::InputKind::KernargSegmentPtr, 1, Type::I32)});
  auto sload = [&](uint64_t offset) {
    return b.add(Op::LoadScalar, Type::I32, {b.add(Op::Add, Type::I64, {kp, b.c64(offset)})}, 0, 4);
  };
  const ValueId out = b.add(Op::Pack64, Type::I64, {sload(0), sload(4)});
  const ValueId in = b.add(Op::Pack64, Type::I64, {sload(8), sload(12)});
  const ValueId mask = sload(16);
  const ValueId local = b.input(ir::InputKind::WorkitemId, 0, Type::I32);
  const ValueId group = b.input(ir::InputKind::WorkgroupId, 0, Type::I32);
  const ValueId launch = b.input(ir::InputKind::LaunchExec, 0, Type::LaneMask32);
  const ValueId exec = b.add(Op::And, Type::LaneMask32, {launch, mask});
  const ValueId gid = b.add(Op::Add, Type::I32, {b.add(Op::Mul, Type::I32, {group, b.c32(workgroup_x)}), local});
  auto at = [&](ValueId base, ValueId index, uint32_t scale_log2, uint64_t offset) {
    const ValueId byte = b.add(Op::ZExt, Type::I64, {b.add(Op::Shl, Type::I32, {index, b.c32(scale_log2)})});
    return b.add(Op::Add, Type::I64, {b.add(Op::Add, Type::I64, {base, byte}), b.c64(offset)});
  };
  const ValueId data = b.add(Op::LoadGlobal, Type::I32, {at(in, gid, 2, 0), launch}, 0, 4);
  const ValueId low = b.add(Op::And, Type::I32, {data, b.c32(0xFF)});
  const ValueId cond = b.add(Op::ICmp, Type::I1, {low, b.c32(0x80)}, 0, static_cast<uint32_t>(ir::Cmp::Ult));
  const ValueId ballot = b.add(Op::Ballot, Type::LaneMask32, {cond, exec});
  const ValueId first = b.add(Op::ReadFirstLane, Type::I32, {data, exec});
  const ValueId value = b.add(Op::Xor, Type::I32, {data, b.add(Op::Shl, Type::I32, {local, b.c32(24)})});
  const ValueId perm = b.add(Op::Bpermute, Type::I32, {data, value, exec});
  const ValueId written = b.add(Op::Predicate, Type::I32, {exec, perm, b.c32(0xDEADBEEFu)});
  const ValueId bit = b.add(Op::ZExt, Type::I32, {b.add(Op::LaneBit, Type::I1, {ballot})});
  const ValueId results[] = {ballot, first, written, bit};
  for (uint32_t i = 0; i < 4; ++i) {
    b.add(Op::StoreGlobal, Type::None, {at(out, gid, 4, 4 * i), results[i], launch}, 0, 4);
  }
  return b.finish();
}

std::vector<uint8_t> input_bytes(size_t words) {
  std::vector<uint8_t> v(words * 4);
  uint32_t x = 0x12345678u;
  for (size_t i = 0; i < words; ++i) {
    x = x * 1664525u + 1013904223u;  // any per-lane data; byte indices hit active and inactive source lanes
    std::memcpy(v.data() + 4 * i, &x, 4);
  }
  return v;
}

std::vector<uint8_t> kernarg(uint64_t out_va, uint64_t in_va, uint32_t mask) {
  std::vector<uint8_t> k(interp::kKernargPadding, 0);
  std::memcpy(k.data(), &out_va, 8);
  std::memcpy(k.data() + 8, &in_va, 8);
  std::memcpy(k.data() + 16, &mask, 4);
  return k;
}

std::vector<uint8_t> interpret(const ir::Kernel& k, uint32_t wg, uint32_t mask) {
  const uint32_t items = kGroups * wg;
  std::vector<uint8_t> out(items * 16, 0), in = input_bytes(items);
  interp::Memory mem;
  const uint64_t out_va = mem.map(out);
  const uint64_t in_va = mem.map(in);
  std::vector<uint8_t> args = kernarg(out_va, in_va, mask);
  const uint64_t args_va = mem.map(args);
  auto r = interp::run(k, {.grid = {kGroups, 1, 1}, .workgroup_size = {wg, 1, 1}}, mem, args_va);
  if (!r) std::fprintf(stderr, "    interpreter: %s\n", r.error().message.c_str());
  VI_REQUIRE(r.has_value());
  return out;
}

std::unique_ptr<vi::gpu::Device> device_or_skip() {
  try {
    return vi::gpu::Device::create();
  } catch (const vi::gpu::NoAdapterError& e) {
    VI_SKIP(std::string("no hardware D3D12 adapter: ") + e.what());
  }
}

dispatch::Program load(const dispatch::Executor& ex, const hlsl::Shader& sh) {
  auto dxil = hlsl::compile(sh);
  if (!dxil) std::fprintf(stderr, "    %s\n", dxil.error().c_str());
  VI_REQUIRE(dxil.has_value());
  auto prog = ex.load(sh, *dxil);
  if (!prog) std::fprintf(stderr, "    %s\n", dispatch::describe(prog.error()).c_str());
  VI_REQUIRE(prog.has_value());
  return std::move(*prog);
}

// Runs the synthetic kernel for every EXEC mask with `lowering`; returns the number of mismatching dwords.
size_t run_wave_ops(const dispatch::Executor& ex, hlsl::BpermuteLowering lowering, uint32_t wg) {
  const ir::Kernel k = wave_ops_kernel(wg);
  VI_REQUIRE(ir::verify(k).has_value());
  hlsl::EmitOptions o = ex.emit_options({wg, 1, 1});
  o.bpermute = lowering;
  auto sh = hlsl::emit(k, o);
  if (!sh) std::fprintf(stderr, "    %s\n", sh.error().message.c_str());
  VI_REQUIRE(sh.has_value() && sh->uses_bpermute && sh->bpermute == lowering);
  const dispatch::Program prog = load(ex, *sh);
  size_t bad = 0;
  for (uint32_t mask : {0xFFFFFFFFu, 0xA5A5A5A5u, 0x00010000u, 0x80000001u, 0x00000000u, 0x7FFFFFFEu}) {
    const std::vector<uint8_t> want = interpret(k, wg, mask);
    const uint32_t items = kGroups * wg;
    std::vector<uint8_t> out(items * 16, 0), in = input_bytes(items);
    const size_t sizes[] = {out.size(), in.size()};
    const std::vector<uint64_t> offsets = dispatch::arena_layout(sizes);
    const std::vector<uint8_t> args =
        kernarg(dispatch::kArenaBase + offsets[0], dispatch::kArenaBase + offsets[1], mask);
    std::vector<std::span<uint8_t>> buffers{out, in};
    auto r = ex.run(prog, {kGroups, 1, 1}, args, buffers);
    if (!r) std::fprintf(stderr, "    %s\n", dispatch::describe(r.error()).c_str());
    VI_REQUIRE(r.has_value());
    for (size_t i = 0; i + 4 <= out.size(); i += 4) {
      uint32_t w, g;
      std::memcpy(&w, want.data() + i, 4);
      std::memcpy(&g, out.data() + i, 4);
      if (w != g && bad++ < 4) {
        static const char* const what[] = {"ballot", "readfirstlane", "bpermute", "lanebit"};
        std::fprintf(stderr, "    %s wg %u mask 0x%08X: item %zu %s interpreter 0x%08X GPU 0x%08X\n",
                     hlsl::to_string(lowering), wg, mask, i / 16, what[(i / 4) % 4], w, g);
      }
    }
  }
  return bad;
}

// Corpus kernel `name` (seed 1, manifest launch) with `lowering`: true when the GPU matches the interpreter.
bool corpus_matches(const dispatch::Executor& ex, const char* name, hlsl::BpermuteLowering lowering) {
  auto corpus = interp::load_corpus(corpus_manifest());
  VI_REQUIRE(corpus.has_value());
  for (const interp::CorpusKernel& ck : *corpus) {
    if (ck.name != name) continue;
    auto co = code_object::parse(read_bytes(corpus_dir() / ck.object));
    VI_REQUIRE(co.has_value());
    auto k = ir::translate(*co, co->kernels[0]);
    VI_REQUIRE(k.has_value());
    hlsl::EmitOptions o = ex.emit_options(ck.dispatch.workgroup_size);
    o.bpermute = lowering;
    auto sh = hlsl::emit(*k, o);
    VI_REQUIRE(sh.has_value());
    const dispatch::Program prog = load(ex, *sh);
    auto in = interp::corpus_inputs(ck, ck.dispatch, ck.seeds.front());
    VI_REQUIRE(in.has_value());
    auto want = *in, got = *in;
    VI_REQUIRE(interp::run_corpus(*k, ck, ck.dispatch, want).has_value());
    auto r = dispatch::run_corpus(ex, prog, k->info, ck, ck.dispatch, got);
    if (!r) std::fprintf(stderr, "    %s\n", dispatch::describe(r.error()).c_str());
    VI_REQUIRE(r.has_value());
    return want == got;
  }
  VI_REQUIRE(false);
  return false;
}

}  // namespace

VI_TEST(gpu_wave_ops_match_interpreter) {
  require_tables();
  auto dev = device_or_skip();
  const dispatch::Executor ex(*dev);
  const hlsl::BpermuteLowering default_lowering = hlsl::EmitOptions{}.bpermute;
  bool default_ok = true;
  for (const hlsl::BpermuteLowering lowering :
       {hlsl::BpermuteLowering::ReadLaneAt, hlsl::BpermuteLowering::UniformLoop}) {
    // 64 = two full waves; 48 = a full wave and a half-filled one (padding lanes outside the launch EXEC).
    const size_t bad = run_wave_ops(ex, lowering, 64) + run_wave_ops(ex, lowering, 48);
    const bool k10 = corpus_matches(ex, "k10_wave_builtins", lowering);
    const bool k11 = corpus_matches(ex, "k11_bpermute", lowering);
    const bool ok = bad == 0 && k10 && k11;
    std::printf("    bpermute lowering %-13s %s the interpreter (synthetic: %zu wrong dwords; k10 %s, k11 %s)%s\n",
                hlsl::to_string(lowering), ok ? "matches" : "DIFFERS FROM", bad, k10 ? "ok" : "differs",
                k11 ? "ok" : "differs", lowering == default_lowering ? "  <- used by default" : "");
    if (lowering == default_lowering) default_ok = ok;
    // The uniform-index loop is defined for any device: it must always match.
    if (lowering == hlsl::BpermuteLowering::UniformLoop) VI_CHECK(ok);
  }
  if (!default_ok) std::fprintf(stderr, "    the default bpermute lowering is wrong on this device (EmitOptions)\n");
  VI_CHECK(default_ok);
  VI_CHECK_EQ(dev->validation_error_count(), 0u);  // 0 unless VI_D3D12_DEBUG / VI_D3D12_GBV enable the debug layer
}

#else

VI_TEST(gpu_wave_ops_match_interpreter) { VI_SKIP("vi_gpu_xlat was built without vi_gpu"); }

#endif
