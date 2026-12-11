// test_gpu_barriers: the barrier scheduler and the LDS sync points of the HLSL backend on the device (hlsl_emitter.h,
// "Barriers" / "LDS sync points"), against the B2 interpreter, in work-groups of 1 to 4 waves (and partial waves):
//   * whole waves ending before the s_barriers that the other waves still run (early_end_kernel), the case HLSL
//     leaves undefined when the barrier sits in wave-divergent control flow;
//   * waves passing different s_barrier instructions (split_barrier_kernel);
//   * LDS traffic between lanes of one wave with no s_barrier, ordered only by sync points (lds_sync_kernel);
//   * kernels that never terminate - every wave looping over an s_barrier, or one wave spinning while the others wait
//     at an s_barrier - end with a StepLimit fault instead of hanging the GPU;
//   * corpus k08_lds_reduce (1, 2, 3 and 4 waves per group, every seed) run repeatedly.
// Every result is bit-exact against the interpreter; with VI_D3D12_DEBUG / VI_D3D12_GBV the debug layer must report no
// error. The kernels are in sync_kernels.h; test_hlsl_scheduler checks the same kernels' emitted text.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "sync_kernels.h"
#include "vi/gpu_xlat/hlsl_emitter.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

#if VI_GPU_XLAT_HAVE_GPU
#include "vi/core/d3d12_agility.h"
#include "vi/gpu_xlat/dispatch.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

constexpr uint32_t kGroups = 3;

std::unique_ptr<vi::gpu::Device> device_or_skip() {
  try {
    return vi::gpu::Device::create();
  } catch (const vi::gpu::NoAdapterError& e) {
    VI_SKIP(std::string("no hardware D3D12 adapter: ") + e.what());
  }
}

dispatch::Program load(const dispatch::Executor& ex, const ir::Kernel& k, uint32_t width) {
  const auto verified = ir::verify(k);
  if (!verified) std::fprintf(stderr, "    %s: verify: %s\n", k.info.name.c_str(), verified.error().c_str());
  VI_REQUIRE(verified.has_value());
  auto sh = hlsl::emit(k, ex.emit_options({width, 1, 1}));
  if (!sh) std::fprintf(stderr, "    %s\n", sh.error().message.c_str());
  VI_REQUIRE(sh.has_value());
  auto dxil = hlsl::compile(*sh);
  if (!dxil) std::fprintf(stderr, "    %s\n", dxil.error().c_str());
  VI_REQUIRE(dxil.has_value());
  auto prog = ex.load(*sh, *dxil);
  if (!prog) std::fprintf(stderr, "    %s\n", dispatch::describe(prog.error()).c_str());
  VI_REQUIRE(prog.has_value());
  return std::move(*prog);
}

struct Outcome {
  std::vector<uint32_t> out;
  std::string error;  // empty: success
  std::optional<dispatch::Fault> fault;
};

Outcome interpret(const ir::Kernel& k, uint32_t width, uint32_t keep, uint32_t iters, uint32_t per_item,
                  uint64_t max_steps) {
  std::vector<uint8_t> out(size_t{kGroups} * width * per_item * 4, 0);
  interp::Memory mem;
  const uint64_t out_va = mem.map(out);
  std::vector<uint8_t> args = sync_kernarg(out_va, keep, iters, width);
  interp::Options opt;
  opt.max_steps_per_wave = max_steps;
  Outcome o;
  auto r = interp::run(k, {.grid = {kGroups, 1, 1}, .workgroup_size = {width, 1, 1}}, mem, mem.map(args), opt);
  if (!r) o.error = r.error().message;
  o.out.resize(out.size() / 4);
  std::memcpy(o.out.data(), out.data(), out.size());
  return o;
}

Outcome on_gpu(const dispatch::Executor& ex, const dispatch::Program& p, uint32_t width, uint32_t keep,
               uint32_t iters, uint32_t per_item, uint32_t max_steps = dispatch::kDefaultMaxSteps) {
  std::vector<uint8_t> out(size_t{kGroups} * width * per_item * 4, 0);
  const size_t sizes[] = {out.size()};
  const std::vector<uint64_t> offsets = dispatch::arena_layout(sizes);
  const std::vector<uint8_t> args = sync_kernarg(dispatch::kArenaBase + offsets[0], keep, iters, width);
  std::vector<std::span<uint8_t>> buffers{out};
  Outcome o;
  auto r = ex.run(p, {kGroups, 1, 1}, args, buffers, max_steps);
  if (!r) {
    o.error = dispatch::describe(r.error());
    o.fault = r.error().fault;
  }
  o.out.resize(out.size() / 4);
  std::memcpy(o.out.data(), out.data(), out.size());
  return o;
}

// GPU == interpreter, both successful; prints the first differences.
bool same(const Outcome& want, const Outcome& got, const char* what) {
  if (!want.error.empty()) std::fprintf(stderr, "    %s: interpreter: %s\n", what, want.error.c_str());
  if (!got.error.empty()) std::fprintf(stderr, "    %s: GPU: %s\n", what, got.error.c_str());
  if (!want.error.empty() || !got.error.empty()) return false;
  size_t bad = 0;
  for (size_t i = 0; i < want.out.size(); ++i) {
    if (want.out[i] != got.out[i] && bad++ < 4) {
      std::fprintf(stderr, "    %s: out[%zu] interpreter 0x%08X GPU 0x%08X\n", what, i, want.out[i], got.out[i]);
    }
  }
  return bad == 0;
}

}  // namespace

VI_TEST(gpu_barriers_with_waves_ending_early) {
  auto dev = device_or_skip();
  const dispatch::Executor ex(*dev);
  const ir::Kernel k = early_end_kernel();
  size_t runs = 0, ended_waves = 0;
  for (const uint32_t width : {32u, 48u, 64u, 96u, 128u}) {
    const dispatch::Program p = load(ex, k, width);
    for (const uint32_t keep : {1u, 20u, 32u, 33u, 40u, 64u, 100u, 128u}) {
      if (keep > width) continue;
      for (const uint32_t iters : {1u, 4u}) {
        char what[96];
        std::snprintf(what, sizeof what, "early_end width %u keep %u iters %u", width, keep, iters);
        VI_CHECK(same(interpret(k, width, keep, iters, 1, 1u << 20), on_gpu(ex, p, width, keep, iters, 1), what));
        ++runs;
        ended_waves += (width + 31) / 32 - (keep + 31) / 32;
      }
    }
  }
  std::printf("    early_end: %zu launches of 1-4 waves per group match the interpreter; %zu wave(s) per group ended "
              "before the s_barriers, summed over the launches\n",
              runs, ended_waves);
  VI_CHECK(ended_waves > 0);
  VI_CHECK_EQ(dev->validation_error_count(), 0u);  // 0 unless the debug layer is enabled
}

VI_TEST(gpu_barriers_at_different_instructions) {
  auto dev = device_or_skip();
  const dispatch::Executor ex(*dev);
  const ir::Kernel k = split_barrier_kernel();
  for (const uint32_t width : {32u, 48u, 64u, 96u, 128u}) {
    const dispatch::Program p = load(ex, k, width);
    char what[64];
    std::snprintf(what, sizeof what, "split_barrier width %u", width);
    VI_CHECK(same(interpret(k, width, 0, 0, 1, 1u << 20), on_gpu(ex, p, width, 0, 0, 1), what));
  }
  std::printf("    split_barrier: wave 0 and the other waves pass different s_barriers; widths 32-128 match\n");
  VI_CHECK_EQ(dev->validation_error_count(), 0u);  // 0 unless the debug layer is enabled
}

VI_TEST(gpu_lds_sync_points_order_one_waves_lanes) {
  auto dev = device_or_skip();
  const dispatch::Executor ex(*dev);
  const ir::Kernel k = lds_sync_kernel();
  for (const uint32_t width : {32u, 64u, 96u}) {
    const dispatch::Program p = load(ex, k, width);
    VI_CHECK_EQ(p.shader.sync_points, 6u);
    for (const uint32_t iters : {1u, 5u}) {
      char what[64];
      std::snprintf(what, sizeof what, "lds_sync width %u iters %u", width, iters);
      VI_CHECK(same(interpret(k, width, 0, iters, 3, 1u << 20), on_gpu(ex, p, width, 0, iters, 3), what));
    }
  }
  std::printf("    lds_sync: 6 LDS sync points; read-after-write, write-after-read and a loop-carried hazard match\n");
  VI_CHECK_EQ(dev->validation_error_count(), 0u);  // 0 unless the debug layer is enabled
}

// A non-terminating kernel must come back with a StepLimit fault (never a GPU hang): the spinning wave ends at its
// step budget and the scheduler releases the waves waiting at s_barrier.
VI_TEST(gpu_barriers_never_hang_on_non_terminating_kernels) {
  auto dev = device_or_skip();
  const dispatch::Executor ex(*dev);
  constexpr uint32_t kSteps = 4096;
  struct Case {
    ir::Kernel k;
    uint32_t width;
  };
  Case cases[] = {{barrier_spin_kernel(), 32}, {barrier_spin_kernel(), 128}, {wave_spin_kernel(), 64},
                  {wave_spin_kernel(), 128}};
  for (const Case& c : cases) {
    const dispatch::Program p = load(ex, c.k, c.width);
    const Outcome want = interpret(c.k, c.width, 0, 0, 1, kSteps);
    VI_CHECK(want.error.find("step limit") != std::string::npos);
    const Outcome got = on_gpu(ex, p, c.width, 0, 0, 1, kSteps);
    std::printf("    %s, %u work-items per group: interpreter \"%s\"; GPU \"%s\"\n", c.k.info.name.c_str(), c.width,
                want.error.c_str(), got.error.c_str());
    VI_REQUIRE(got.fault.has_value());
    VI_CHECK(got.fault->kind == hlsl::abi::FaultKind::StepLimit);
    if (c.k.info.name == "wave_spin") VI_CHECK_EQ(got.fault->wave, 0u);  // the spinning wave is wave 0
  }
  VI_CHECK(SUCCEEDED(dev->removed_reason()));  // no TDR: the device is still there
  VI_CHECK_EQ(dev->validation_error_count(), 0u);  // 0 unless the debug layer is enabled
}

// Corpus k08 (LDS tree reduction with 8 s_barriers) at 1, 2, 3 and 4 waves per group, every seed, five times over.
VI_TEST(gpu_barriers_k08_one_to_four_waves_repeated) {
  require_tables();
  auto dev = device_or_skip();
  const dispatch::Executor ex(*dev);
  auto corpus = interp::load_corpus(corpus_manifest());
  VI_REQUIRE(corpus.has_value());
  const auto ck =
      std::find_if(corpus->begin(), corpus->end(), [](const auto& c) { return c.name == "k08_lds_reduce"; });
  VI_REQUIRE(ck != corpus->end());
  auto co = code_object::parse(read_bytes(corpus_dir() / ck->object));
  VI_REQUIRE(co.has_value());
  auto k = ir::translate(*co, co->kernels[0]);
  VI_REQUIRE(k.has_value());
  std::vector<interp::Dispatch> launches{ck->dispatch};
  launches.insert(launches.end(), ck->alt_dispatches.begin(), ck->alt_dispatches.end());
  size_t runs = 0;
  std::vector<uint32_t> waves;
  for (const interp::Dispatch& d : launches) {
    waves.push_back((d.workgroup_size[0] + 31) / 32);
    auto sh = hlsl::emit(*k, ex.emit_options(d.workgroup_size));
    VI_REQUIRE(sh.has_value());
    auto dxil = hlsl::compile(*sh);
    VI_REQUIRE(dxil.has_value());
    auto prog = ex.load(*sh, *dxil);
    VI_REQUIRE(prog.has_value());
    for (int repeat = 0; repeat < 5; ++repeat) {
      for (uint32_t seed : ck->seeds) {
        auto in = interp::corpus_inputs(*ck, d, seed);
        VI_REQUIRE(in.has_value());
        auto want = *in, got = *in;
        VI_REQUIRE(interp::run_corpus(*k, *ck, d, want).has_value());
        auto r = dispatch::run_corpus(ex, *prog, k->info, *ck, d, got);
        if (!r) std::fprintf(stderr, "    %s\n", dispatch::describe(r.error()).c_str());
        VI_REQUIRE(r.has_value());
        VI_CHECK(want == got);
        ++runs;
      }
    }
  }
  std::sort(waves.begin(), waves.end());
  VI_CHECK((waves == std::vector<uint32_t>{1, 2, 3, 4}));
  std::printf("    k08_lds_reduce: %zu runs (1, 2, 3, 4 waves per group x %zu seeds x 5) match the interpreter\n", runs,
              ck->seeds.size());
  std::printf("    D3D12 debug layer %s, GPU-based validation %s\n", dev->runtime().debug_layer ? "on" : "off",
              dev->runtime().gpu_based_validation ? "on" : "off");
  VI_CHECK_EQ(dev->validation_error_count(), 0u);  // 0 unless the debug layer is enabled
}

#else

VI_TEST(gpu_barriers) { VI_SKIP("vi_gpu_xlat was built without vi_gpu"); }

#endif
