// Offscreen rendering: 256x256 RGBA8 render target, clear to a known colour, draw a known triangle, copy to
// a readback buffer and verify pixels exactly.
#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

#include "gpu_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/gpu/kernels.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::gpu;
using namespace vi::gpu::test;

namespace {

constexpr UINT kSize = 256;
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
// Colours chosen to be exactly representable after float -> UNORM8 (x * 255 lands on an integer).
constexpr float kClear[4] = {0.0f, 0.0f, 1.0f, 1.0f};               // -> (0, 0, 255, 255)
constexpr float kTriangle[4] = {1.0f, 128.0f / 255.0f, 0.0f, 1.0f};  // -> (255, 128, 0, 255)
constexpr std::array<uint8_t, 4> kClearRGBA = {0, 0, 255, 255};
constexpr std::array<uint8_t, 4> kTriRGBA = {255, 128, 0, 255};

struct Image {
  std::vector<uint8_t> bytes;
  UINT row_pitch = 0;
  std::array<uint8_t, 4> at(UINT x, UINT y) const {
    const size_t o = static_cast<size_t>(y) * row_pitch + static_cast<size_t>(x) * 4;
    return {bytes[o], bytes[o + 1], bytes[o + 2], bytes[o + 3]};
  }
};

// Renders `vs` + SolidPS over a cleared RT and returns the image.
Image render(Device& dev, ShaderId vs) {
  ID3D12Device* d = dev.d3d();

  D3D12_RESOURCE_DESC rt_desc{};
  rt_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  rt_desc.Alignment = 0;
  rt_desc.Width = kSize;
  rt_desc.Height = kSize;
  rt_desc.DepthOrArraySize = 1;
  rt_desc.MipLevels = 1;
  rt_desc.Format = kFormat;
  rt_desc.SampleDesc.Count = 1;
  rt_desc.SampleDesc.Quality = 0;
  rt_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  rt_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  D3D12_CLEAR_VALUE clear{};
  clear.Format = kFormat;
  std::memcpy(clear.Color, kClear, sizeof kClear);
  const D3D12_HEAP_PROPERTIES heap = heap_properties(D3D12_HEAP_TYPE_DEFAULT);
  ComPtr<ID3D12Resource> rt;
  VI_GPU_CHECK(d->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rt_desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                          &clear, IID_PPV_ARGS(&rt)));
  rt->SetName(L"test.rt");

  D3D12_DESCRIPTOR_HEAP_DESC hd{};
  hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  hd.NumDescriptors = 1;
  hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
  hd.NodeMask = 0;
  ComPtr<ID3D12DescriptorHeap> rtv_heap;
  VI_GPU_CHECK(d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv_heap)));
  const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
  d->CreateRenderTargetView(rt.Get(), nullptr, rtv);

  const RootSignature rs = create_graphics_root_signature(d);
  const auto pso = create_graphics_pso(d, solid_pso_desc(rs, vs, ShaderId::SolidPS, kFormat));

  D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
  UINT rows = 0;
  UINT64 row_bytes = 0, total = 0;
  d->GetCopyableFootprints(&rt_desc, 0, 1, 0, &fp, &rows, &row_bytes, &total);
  ComPtr<ID3D12Resource> rb = create_buffer(d, total, heap_properties(D3D12_HEAP_TYPE_READBACK),
                                            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE, L"test.rt_rb");

  CommandContext ctx(d, D3D12_COMMAND_LIST_TYPE_DIRECT);
  ID3D12GraphicsCommandList* cl = ctx.list();
  cl->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
  cl->ClearRenderTargetView(rtv, kClear, 0, nullptr);
  const D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(kSize), static_cast<float>(kSize), 0.0f, 1.0f};
  const D3D12_RECT scissor{0, 0, static_cast<LONG>(kSize), static_cast<LONG>(kSize)};
  cl->RSSetViewports(1, &vp);
  cl->RSSetScissorRects(1, &scissor);
  cl->SetGraphicsRootSignature(rs.get());
  cl->SetPipelineState(pso.Get());
  float constants[graphics_root::kNumConstants] = {kTriangle[0], kTriangle[1], kTriangle[2], kTriangle[3], 0, 0, 0, 0};
  cl->SetGraphicsRoot32BitConstants(graphics_root::kConstants, graphics_root::kNumConstants, constants, 0);
  cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  cl->DrawInstanced(3, 1, 0, 0);
  transition(cl, rt.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
  D3D12_TEXTURE_COPY_LOCATION dst{};
  dst.pResource = rb.Get();
  dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  dst.PlacedFootprint = fp;
  D3D12_TEXTURE_COPY_LOCATION src{};
  src.pResource = rt.Get();
  src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  src.SubresourceIndex = 0;
  cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  dev.queue().execute_and_wait(ctx);

  Image img;
  img.row_pitch = fp.Footprint.RowPitch;
  img.bytes.resize(static_cast<size_t>(total));
  void* p = nullptr;
  const D3D12_RANGE read{0, static_cast<SIZE_T>(total)};
  VI_GPU_CHECK(rb->Map(0, &read, &p));
  std::memcpy(img.bytes.data(), p, img.bytes.size());
  const D3D12_RANGE written{0, 0};
  rb->Unmap(0, &written);
  return img;
}

}  // namespace

VI_TEST(offscreen_triangle_exact_pixels) {
  auto dev = device_or_skip();
  const Image img = render(*dev, ShaderId::TriangleVS);
  VI_CHECK(img.row_pitch >= kSize * 4);
  // Centre pixel lies inside (-0.5,-0.5),(0,0.5),(0.5,-0.5); the corners and the top-centre do not.
  VI_CHECK(img.at(kSize / 2, kSize / 2) == kTriRGBA);
  VI_CHECK(img.at(0, 0) == kClearRGBA);
  VI_CHECK(img.at(kSize - 1, 0) == kClearRGBA);
  VI_CHECK(img.at(0, kSize - 1) == kClearRGBA);
  VI_CHECK(img.at(kSize - 1, kSize - 1) == kClearRGBA);
  VI_CHECK(img.at(kSize / 2, 20) == kClearRGBA);
  // Every pixel is exactly one of the two colours (no blending/garbage), and both appear.
  uint32_t tri = 0, clr = 0, other = 0;
  for (UINT y = 0; y < kSize; ++y)
    for (UINT x = 0; x < kSize; ++x) {
      const auto c = img.at(x, y);
      if (c == kTriRGBA) ++tri;
      else if (c == kClearRGBA) ++clr;
      else ++other;
    }
  std::printf("  triangle_px=%u clear_px=%u other_px=%u centre=(%u,%u,%u,%u)\n", tri, clr, other,
              img.at(kSize / 2, kSize / 2)[0], img.at(kSize / 2, kSize / 2)[1], img.at(kSize / 2, kSize / 2)[2],
              img.at(kSize / 2, kSize / 2)[3]);
  VI_CHECK_EQ(other, 0u);
  // Triangle area = 0.5 * 128 px * 128 px = 8192 px (exact under the top-left fill rule for these edges is
  // not asserted; it must be close).
  VI_CHECK(tri > 8000 && tri < 8400);
  expect_no_validation_errors(*dev);
}

VI_TEST(offscreen_fullscreen_triangle_covers_all) {
  auto dev = device_or_skip();
  const Image img = render(*dev, ShaderId::FullscreenVS);
  uint32_t bad = 0;
  for (UINT y = 0; y < kSize; ++y)
    for (UINT x = 0; x < kSize; ++x) bad += img.at(x, y) != kTriRGBA;
  VI_CHECK_EQ(bad, 0u);
  expect_no_validation_errors(*dev);
}
