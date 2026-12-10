// IPresentPath "dxgi" (frame_gen=off): plain flip-model swap chain. Same rules as the Phase 0 frame-pacing harness
// (src/gpu_ext/frame_pacing.cpp): FLIP_DISCARD, 3 buffers, FRAME_LATENCY_WAITABLE_OBJECT + SetMaximumFrameLatency,
// ALLOW_TEARING only when vsync is off and DXGI reports support (then Present(0, DXGI_PRESENT_ALLOW_TEARING)).
#include <algorithm>
#include <memory>

#include "vi/gpu/device.h"
#include "vi/refrender/feature.h"

namespace vi::refrender {
namespace {

using vi::gpu::ComPtr;

class DxgiPresent final : public IPresentPath {
 public:
  void create_swap_chain(RenderServices& rs, const SwapChainParams& p) override {
    ComPtr<IDXGIFactory5> f5;
    VI_GPU_CHECK(rs.device().factory()->QueryInterface(IID_PPV_ARGS(&f5)));
    BOOL tearing = FALSE;
    if (FAILED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing))) tearing = FALSE;
    tearing_supported_ = tearing != FALSE;
    tearing_ = !p.vsync && tearing_supported_;

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = p.width;
    sd.Height = p.height;
    sd.Format = p.format;
    sd.Stereo = FALSE;
    sd.SampleDesc = {1, 0};
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = p.buffer_count;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
    ComPtr<IDXGISwapChain1> sc1;
    VI_GPU_CHECK(f5->CreateSwapChainForHwnd(rs.queue(), p.hwnd, &sd, nullptr, nullptr, &sc1));
    f5->MakeWindowAssociation(p.hwnd, DXGI_MWA_NO_ALT_ENTER);
    VI_GPU_CHECK(sc1.As(&sc_));
    max_latency_ = std::clamp<uint32_t>(p.max_frame_latency, 1, 16);
    VI_GPU_CHECK(sc_->SetMaximumFrameLatency(max_latency_));
  }

  IDXGISwapChain3* swap_chain() override { return sc_.Get(); }
  bool tearing_enabled() const override { return tearing_; }

  PresentOutcome present(const PresentFrame& f) override {
    const UINT sync = f.vsync ? 1u : 0u;
    const UINT flags = (!f.vsync && tearing_) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    PresentOutcome o;
    o.hr = sc_->Present(sync, flags);
    o.frames_presented = 1;
    return o;
  }

  void shutdown() override { sc_.Reset(); }

  vi::json::Value describe() const override {
    vi::json::Value d = vi::json::Value::object();
    d["tearing_supported"] = tearing_supported_;
    d["tearing"] = tearing_;
    d["max_frame_latency"] = max_latency_;
    return d;
  }

 private:
  ComPtr<IDXGISwapChain3> sc_;
  bool tearing_supported_ = false;
  bool tearing_ = false;
  uint32_t max_latency_ = 1;
};

const Registrar kRegistrar(FeatureKind::PresentPath, "dxgi", [] { return std::make_unique<DxgiPresent>(); },
                           FeatureTraits{.setting_value = "off",
                                         .description = "DXGI flip-model present, no frame generation"});

}  // namespace
}  // namespace vi::refrender
