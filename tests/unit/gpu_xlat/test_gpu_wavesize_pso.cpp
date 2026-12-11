// test_gpu_wavesize_pso: the Arc 140V reports WaveLaneCountMin/Max 16/32 (config/hardware_profile.json:1066-1067), so
// the backend forces [WaveSize(32)]. Checked on the device through the backend's own compile / load / run path:
//   * a probe shader with the backend's root signature records WaveGetLaneCount(), WaveGetLaneIndex() and the active
//     lane count of every thread: all 32, every lane index 0..31 once per wave;
//   * a translated corpus kernel carries [WaveSize(32)], its PSO is created, and it runs without the PartialWave fault
//     its preamble raises when WaveGetLaneCount() != 32 or a wave is not full.
#include <array>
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

namespace {

constexpr uint32_t kThreads = 128;
constexpr uint32_t kGroups = 4;

std::string probe_source() {
  return std::string("RWByteAddressBuffer vi_arena : register(u0);\n[RootSignature(\"") + hlsl::abi::kRootSignature +
         "\")]\n[WaveSize(32)]\n[numthreads(" + std::to_string(kThreads) +
         ", 1, 1)]\n"
         "void main(uint3 group : SV_GroupID, uint index : SV_GroupIndex) {\n"
         "  const uint at = (group.x * " + std::to_string(kThreads) + "u + index) * 12u;\n"
         "  vi_arena.Store3(at, uint3(WaveGetLaneCount(), WaveGetLaneIndex(), WaveActiveCountBits(true)));\n"
         "}\n";
}

std::unique_ptr<vi::gpu::Device> device_or_skip() {
  try {
    return vi::gpu::Device::create();
  } catch (const vi::gpu::NoAdapterError& e) {
    VI_SKIP(std::string("no hardware D3D12 adapter: ") + e.what());
  }
}

}  // namespace

VI_TEST(gpu_wavesize_probe_observes_32_lanes) {
  auto dev = device_or_skip();
  const dispatch::Executor ex(*dev);
  hlsl::Shader sh;
  sh.name = "wave_size_probe";
  sh.source = probe_source();
  sh.profile = "cs_6_6";
  sh.denorm = "preserve";
  auto dxil = hlsl::compile(sh);
  if (!dxil) std::fprintf(stderr, "    %s\n", dxil.error().c_str());
  VI_REQUIRE(dxil.has_value());
  auto prog = ex.load(sh, *dxil);
  if (!prog) std::fprintf(stderr, "    %s\n", dispatch::describe(prog.error()).c_str());
  VI_REQUIRE(prog.has_value());

  std::vector<uint8_t> out(kGroups * kThreads * 12, 0xFF);
  std::vector<std::span<uint8_t>> buffers{out};
  const std::vector<uint8_t> no_kernarg(4, 0);
  auto r = ex.run(*prog, {kGroups, 1, 1}, no_kernarg, buffers);
  if (!r) std::fprintf(stderr, "    %s\n", dispatch::describe(r.error()).c_str());
  VI_REQUIRE(r.has_value());
  size_t wrong = 0;
  for (uint32_t g = 0; g < kGroups; ++g) {
    std::array<uint32_t, 32> lanes{};
    for (uint32_t t = 0; t < kThreads; ++t) {
      uint32_t v[3];
      std::memcpy(v, out.data() + (size_t{g} * kThreads + t) * 12, sizeof v);
      wrong += v[0] != 32 || v[2] != 32 || v[1] >= 32;
      if (v[1] < 32) ++lanes[v[1]];
    }
    for (uint32_t n : lanes) wrong += n != kThreads / 32;
  }
  std::printf("    %u threads in %u groups: WaveGetLaneCount() == 32 and full waves everywhere: %s\n",
              kGroups * kThreads, kGroups, wrong == 0 ? "yes" : "NO");
  VI_CHECK_EQ(wrong, size_t{0});
  VI_CHECK_EQ(dev->validation_error_count(), 0u);  // 0 unless VI_D3D12_DEBUG / VI_D3D12_GBV enable the debug layer
}

VI_TEST(gpu_wavesize_translated_kernel_pso) {
  require_tables();
  auto dev = device_or_skip();
  const dispatch::Executor ex(*dev);
  auto corpus = interp::load_corpus(corpus_manifest());
  VI_REQUIRE(corpus.has_value());
  for (const interp::CorpusKernel& ck : *corpus) {
    if (ck.name != "k10_wave_builtins") continue;
    auto co = code_object::parse(read_bytes(corpus_dir() / ck.object));
    VI_REQUIRE(co.has_value());
    auto k = ir::translate(*co, co->kernels[0]);
    VI_REQUIRE(k.has_value());
    auto sh = hlsl::emit(*k, ex.emit_options(ck.dispatch.workgroup_size));
    VI_REQUIRE(sh.has_value());
    VI_CHECK(sh->source.find("[WaveSize(32)]") != std::string::npos);
    VI_CHECK(sh->source.find("WaveGetLaneCount() != 32u") != std::string::npos);
    auto dxil = hlsl::compile(*sh);
    VI_REQUIRE(dxil.has_value());
    auto prog = ex.load(*sh, *dxil);
    if (!prog) std::fprintf(stderr, "    %s\n", dispatch::describe(prog.error()).c_str());
    VI_REQUIRE(prog.has_value());
    auto args = interp::corpus_inputs(ck, ck.dispatch, ck.seeds.front());
    VI_REQUIRE(args.has_value());
    auto r = dispatch::run_corpus(ex, *prog, k->info, ck, ck.dispatch, *args);
    if (!r) std::fprintf(stderr, "    %s\n", dispatch::describe(r.error()).c_str());
    VI_REQUIRE(r.has_value());  // a PartialWave fault would be an error here
    std::printf("    %s: [WaveSize(32)] PSO created, ran without a wave-size fault\n", ck.name.c_str());
    VI_CHECK_EQ(dev->validation_error_count(), 0u);  // 0 unless the debug layer is enabled
    return;
  }
  VI_REQUIRE(false);
}

#else

VI_TEST(gpu_wavesize_pso) { VI_SKIP("vi_gpu_xlat was built without vi_gpu"); }

#endif
