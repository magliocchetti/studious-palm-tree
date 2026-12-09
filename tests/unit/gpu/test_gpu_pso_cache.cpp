// PSO cache: key determinism, store -> save -> reload-from-disk -> hit, invalidation paths, and the
// reloaded PSOs actually execute correctly.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <string>
#include <vector>

#include "gpu_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/gpu/kernels.h"
#include "vi/gpu/pso_cache.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::gpu;
using namespace vi::gpu::test;

namespace {

// Unique scratch directory under %TEMP%, removed on scope exit.
struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const char* tag) {
    std::error_code ec;
    path = std::filesystem::temp_directory_path(ec) /
           ("vi_gpu_test_" + std::string(tag) + "_" + std::to_string(GetCurrentProcessId()));
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path, ec);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

std::vector<uint8_t> read_file(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}
void write_file(const std::filesystem::path& p, const std::vector<uint8_t>& data) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

// Runs the transform kernel through `pso` and checks dst[i] == i*5+11 exactly.
bool run_transform(Device& dev, const RootSignature& rs, ID3D12PipelineState* pso) {
  ID3D12Device* d = dev.d3d();
  const NullBindings nulls(d);
  constexpr uint32_t N = 4096 + 5;
  ComPtr<ID3D12Resource> out = create_buffer(d, N * 4, heap_properties(D3D12_HEAP_TYPE_DEFAULT),
                                             D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  CommandContext ctx(d, D3D12_COMMAND_LIST_TYPE_DIRECT);
  record_transform(ctx.list(), rs, pso, nulls, N, 5, 11, 0, 0, out->GetGPUVirtualAddress());
  dev.queue().execute_and_wait(ctx);
  const auto bytes = readback_buffer(dev, out.Get(), 0, N * 4);
  for (uint32_t i = 0; i < N; ++i) {
    uint32_t v;
    std::memcpy(&v, bytes.data() + i * 4, 4);
    if (v != i * 5 + 11) return false;
  }
  return true;
}

}  // namespace

VI_TEST(pso_key_determinism_and_sensitivity) {
  // Pure CPU: no device needed (root signature hash supplied directly).
  D3D12_COMPUTE_PIPELINE_STATE_DESC c{};
  c.CS = shader_bytecode(ShaderId::TransformCS);
  const uint64_t k1 = pso_key(c, 42);
  VI_CHECK_EQ(k1, pso_key(c, 42));
  VI_CHECK(k1 != pso_key(c, 43));  // root signature participates
  D3D12_COMPUTE_PIPELINE_STATE_DESC c2 = c;
  c2.CS = shader_bytecode(ShaderId::CopyCS);
  VI_CHECK(k1 != pso_key(c2, 42));  // bytecode participates
  c2 = c;
  c2.pRootSignature = reinterpret_cast<ID3D12RootSignature*>(uintptr_t{0x1000});
  VI_CHECK_EQ(k1, pso_key(c2, 42));  // pointers never participate

  // Graphics: padding bytes must not leak into the key.
  RootSignature fake;
  fake.hash = 7;
  alignas(D3D12_GRAPHICS_PIPELINE_STATE_DESC) unsigned char raw_a[sizeof(D3D12_GRAPHICS_PIPELINE_STATE_DESC)];
  alignas(D3D12_GRAPHICS_PIPELINE_STATE_DESC) unsigned char raw_b[sizeof(D3D12_GRAPHICS_PIPELINE_STATE_DESC)];
  std::memset(raw_a, 0x00, sizeof raw_a);
  std::memset(raw_b, 0xFF, sizeof raw_b);
  auto* ga = new (raw_a) D3D12_GRAPHICS_PIPELINE_STATE_DESC;  // default-init: padding keeps memset bytes
  auto* gb = new (raw_b) D3D12_GRAPHICS_PIPELINE_STATE_DESC;
  const D3D12_GRAPHICS_PIPELINE_STATE_DESC ref =
      solid_pso_desc(fake, ShaderId::TriangleVS, ShaderId::SolidPS, DXGI_FORMAT_R8G8B8A8_UNORM);
  // Field-wise copy (assignment copies padding unpredictably; copy members explicitly).
  for (auto* g : {ga, gb}) {
    g->pRootSignature = nullptr;
    g->VS = ref.VS;
    g->PS = ref.PS;
    g->DS = ref.DS;
    g->HS = ref.HS;
    g->GS = ref.GS;
    g->StreamOutput = ref.StreamOutput;
    g->BlendState.AlphaToCoverageEnable = ref.BlendState.AlphaToCoverageEnable;
    g->BlendState.IndependentBlendEnable = ref.BlendState.IndependentBlendEnable;
    for (int i = 0; i < 8; ++i) {
      auto& t = g->BlendState.RenderTarget[i];
      const auto& s = ref.BlendState.RenderTarget[i];
      t.BlendEnable = s.BlendEnable;
      t.LogicOpEnable = s.LogicOpEnable;
      t.SrcBlend = s.SrcBlend;
      t.DestBlend = s.DestBlend;
      t.BlendOp = s.BlendOp;
      t.SrcBlendAlpha = s.SrcBlendAlpha;
      t.DestBlendAlpha = s.DestBlendAlpha;
      t.BlendOpAlpha = s.BlendOpAlpha;
      t.LogicOp = s.LogicOp;
      t.RenderTargetWriteMask = s.RenderTargetWriteMask;
    }
    g->SampleMask = ref.SampleMask;
    g->RasterizerState = ref.RasterizerState;  // no padding in this struct
    g->DepthStencilState.DepthEnable = ref.DepthStencilState.DepthEnable;
    g->DepthStencilState.DepthWriteMask = ref.DepthStencilState.DepthWriteMask;
    g->DepthStencilState.DepthFunc = ref.DepthStencilState.DepthFunc;
    g->DepthStencilState.StencilEnable = ref.DepthStencilState.StencilEnable;
    g->DepthStencilState.StencilReadMask = ref.DepthStencilState.StencilReadMask;
    g->DepthStencilState.StencilWriteMask = ref.DepthStencilState.StencilWriteMask;
    g->DepthStencilState.FrontFace = ref.DepthStencilState.FrontFace;
    g->DepthStencilState.BackFace = ref.DepthStencilState.BackFace;
    g->InputLayout = ref.InputLayout;
    g->IBStripCutValue = ref.IBStripCutValue;
    g->PrimitiveTopologyType = ref.PrimitiveTopologyType;
    g->NumRenderTargets = ref.NumRenderTargets;
    for (int i = 0; i < 8; ++i) g->RTVFormats[i] = ref.RTVFormats[i];
    g->DSVFormat = ref.DSVFormat;
    g->SampleDesc = ref.SampleDesc;
    g->NodeMask = ref.NodeMask;
    g->CachedPSO = ref.CachedPSO;
    g->Flags = ref.Flags;
  }
  VI_CHECK(std::memcmp(raw_a, raw_b, sizeof raw_a) != 0);  // the raw bytes do differ (padding)
  VI_CHECK_EQ(pso_key(*ga, 7), pso_key(*gb, 7));
  VI_CHECK_EQ(pso_key(*ga, 7), pso_key(ref, 7));
  D3D12_GRAPHICS_PIPELINE_STATE_DESC g2 = ref;
  g2.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
  VI_CHECK(pso_key(g2, 7) != pso_key(ref, 7));
  g2 = ref;
  g2.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
  VI_CHECK(pso_key(g2, 7) != pso_key(ref, 7));
  g2 = ref;
  g2.VS = shader_bytecode(ShaderId::FullscreenVS);
  VI_CHECK(pso_key(g2, 7) != pso_key(ref, 7));
}

VI_TEST(pso_cache_roundtrip_hit_from_disk) {
  auto dev = device_or_skip();
  ID3D12Device* d = dev->d3d();
  TempDir tmp("pso_roundtrip");
  const PsoCacheIdentity id = make_pso_cache_identity(*dev);
  VI_CHECK(id.vendor_id != 0);
  VI_CHECK(id.umd_version != 0);
  VI_CHECK(id.runtime_version != 0);
  const RootSignature crs = create_compute_root_signature(d);
  const RootSignature grs = create_graphics_root_signature(d);
  const auto cdesc = compute_pso_desc(crs, ShaderId::TransformCS);
  const auto gdesc = solid_pso_desc(grs, ShaderId::TriangleVS, ShaderId::SolidPS, DXGI_FORMAT_R8G8B8A8_UNORM);

  std::filesystem::path file;
  {
    PsoCache cache(d, id, tmp.path, "roundtrip");
    if (!cache.library_supported())
      VI_SKIP("ID3D12PipelineLibrary unsupported by driver: " + hr_string(cache.last_library_hr()));
    VI_CHECK(cache.open_result() == PsoCache::OpenResult::Fresh);
    const auto p1 = cache.get_compute(cdesc, crs.hash);
    const auto p2 = cache.get_graphics(gdesc, grs.hash);
    VI_REQUIRE(p1 && p2);
    VI_CHECK_EQ(cache.misses(), 2ull);
    VI_CHECK_EQ(cache.stores(), 2ull);
    VI_CHECK_EQ(cache.hits(), 0ull);
    const auto p3 = cache.get_compute(cdesc, crs.hash);  // in-memory library hit
    VI_CHECK(p3 != nullptr);
    VI_CHECK_EQ(cache.hits(), 1ull);
    VI_CHECK(cache.dirty());
    VI_CHECK(cache.save());
    VI_CHECK(!cache.dirty());
    file = cache.file_path();
  }
  VI_REQUIRE(std::filesystem::exists(file));
  VI_CHECK(std::filesystem::file_size(file) > sizeof(PsoCache::FileHeader));
  VI_CHECK(!std::filesystem::exists(std::filesystem::path(file).concat(L".tmp")));

  {
    PsoCache cache(d, id, tmp.path, "roundtrip");
    VI_CHECK(cache.open_result() == PsoCache::OpenResult::Loaded);
    const auto pc = cache.get_compute(cdesc, crs.hash);
    const auto pg = cache.get_graphics(gdesc, grs.hash);
    VI_REQUIRE(pc && pg);
    VI_CHECK_EQ(cache.hits(), 2ull);  // both re-created from the on-disk library
    VI_CHECK_EQ(cache.misses(), 0ull);
    VI_CHECK(!cache.dirty());
    VI_CHECK(cache.save());  // nothing new -> no-op success
    std::printf("  reload stats %s\n", cache.stats().dump(0).c_str());
    // The PSO that came out of the library must actually work.
    VI_CHECK(run_transform(*dev, crs, pc.Get()));
  }
  expect_no_validation_errors(*dev);
}

VI_TEST(pso_cache_invalidation) {
  auto dev = device_or_skip();
  ID3D12Device* d = dev->d3d();
  TempDir tmp("pso_invalidate");
  const PsoCacheIdentity id = make_pso_cache_identity(*dev);
  const RootSignature crs = create_compute_root_signature(d);
  const auto cdesc = compute_pso_desc(crs, ShaderId::TransformCS);

  std::filesystem::path file;
  {
    PsoCache cache(d, id, tmp.path, "inv");
    if (!cache.library_supported()) VI_SKIP("ID3D12PipelineLibrary unsupported by driver");
    cache.get_compute(cdesc, crs.hash);
    VI_REQUIRE(cache.save());
    file = cache.file_path();
  }
  const std::vector<uint8_t> good = read_file(file);
  VI_REQUIRE(good.size() > sizeof(PsoCache::FileHeader));

  auto reopen = [&](PsoCache::OpenResult expect, const PsoCacheIdentity& ident) {
    PsoCache cache(d, ident, tmp.path, "inv");
    VI_CHECK_EQ(std::string(PsoCache::to_string(cache.open_result())), std::string(PsoCache::to_string(expect)));
    const auto p = cache.get_compute(cdesc, crs.hash);
    VI_CHECK(p != nullptr);
    const bool expect_hit = expect == PsoCache::OpenResult::Loaded;
    VI_CHECK_EQ(cache.hits(), expect_hit ? 1ull : 0ull);
    VI_CHECK_EQ(cache.misses(), expect_hit ? 0ull : 1ull);
    VI_CHECK(cache.save());
  };

  // 1) Driver update: same file, identity with a different UMD version -> invalidated, rebuilt, saved.
  PsoCacheIdentity newer = id;
  newer.umd_version += 1;
  reopen(PsoCache::OpenResult::InvalidatedIdentity, newer);
  reopen(PsoCache::OpenResult::Loaded, newer);  // the rewrite is valid for the new identity
  // 2) Runtime (D3D12Core) update.
  PsoCacheIdentity rt_changed = newer;
  rt_changed.runtime_version += 1;
  reopen(PsoCache::OpenResult::InvalidatedIdentity, rt_changed);

  // 3) Corrupted blob byte -> hash mismatch.
  std::vector<uint8_t> bad = good;
  bad[bad.size() / 2 + sizeof(PsoCache::FileHeader) / 2] ^= 0x5A;
  write_file(file, bad);
  reopen(PsoCache::OpenResult::InvalidatedCorrupt, id);
  // 4) Truncated file.
  write_file(file, std::vector<uint8_t>(good.begin(), good.begin() + 40));
  reopen(PsoCache::OpenResult::InvalidatedCorrupt, id);
  // 5) Header lies about blob size.
  bad = good;
  PsoCache::FileHeader h;
  std::memcpy(&h, bad.data(), sizeof h);
  h.blob_size += 1000;
  std::memcpy(bad.data(), &h, sizeof h);
  write_file(file, bad);
  reopen(PsoCache::OpenResult::InvalidatedCorrupt, id);
  // 6) Pristine file is accepted again.
  write_file(file, good);
  reopen(PsoCache::OpenResult::Loaded, id);
  // 7) Header, identity and blob hash all valid, but the blob is not a pipeline library: the driver/runtime
  //    must refuse it (CreatePipelineLibrary fails) -> rebuilt from scratch, rewritten, then loads again.
  {
    std::vector<uint8_t> forged(sizeof(PsoCache::FileHeader) + 512);
    for (size_t i = sizeof(PsoCache::FileHeader); i < forged.size(); ++i) forged[i] = static_cast<uint8_t>(i * 37u + 11u);
    std::memcpy(&h, good.data(), sizeof h);  // identity fields from the genuine file
    h.blob_size = forged.size() - sizeof h;
    h.blob_hash = fnv1a64(forged.data() + sizeof h, static_cast<size_t>(h.blob_size));
    std::memcpy(forged.data(), &h, sizeof h);
    write_file(file, forged);
    reopen(PsoCache::OpenResult::InvalidatedDriver, id);
    reopen(PsoCache::OpenResult::Loaded, id);
  }
  expect_no_validation_errors(*dev);
}

VI_TEST(pso_cache_selftest_json) {
  auto dev = device_or_skip();
  TempDir tmp("pso_selftest");
  const vi::json::Value r = pso_cache_selftest(*dev, tmp.path);
  std::printf("  selftest %s\n", r.dump(0).c_str());
  if (!jbool(r.find("library_supported"), true)) VI_SKIP("ID3D12PipelineLibrary unsupported by driver");
  VI_CHECK(jbool(r.find("ok")));
  VI_CHECK_EQ(jstr(r.find("second_open")), std::string("loaded"));
  VI_CHECK_EQ(juint(r.find("second_hits")), 1ull);
  expect_no_validation_errors(*dev);
}
