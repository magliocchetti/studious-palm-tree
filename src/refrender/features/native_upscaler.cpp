// IUpscaler "native" (upscaler=native): internal extent = output x render_scale, bilinear resample with the core's
// upscale_native_cs. No jitter.
#include <algorithm>
#include <cmath>
#include <memory>

#include "vi/gpu/kernels.h"
#include "vi/refrender/feature.h"

namespace vi::refrender {
namespace {

struct UpscaleConstants {  // mirrors shaders/upscale_native_cs.hlsl (16 dwords)
  uint32_t src_srv, dst_uav, src_width, src_height, dst_width, dst_height, pad[10];
};
static_assert(sizeof(UpscaleConstants) == 64);

class NativeUpscaler final : public IUpscaler {
 public:
  Extent input_extent(Extent output, const Settings& s) const override {
    const double scale = s.number("render_scale");
    auto dim = [scale](uint32_t v) {
      return static_cast<uint32_t>(std::max<long>(1, std::lround(static_cast<double>(v) * scale)));
    };
    return {dim(output.width), dim(output.height)};
  }

  void init(RenderServices& rs, Extent input, Extent output) override {
    pso_ = rs.compute_pso(rs.core_shader(CoreShader::UpscaleNativeCS));
    pso_->SetName(L"refrender.upscale_native_cs");
    input_ = input;
    output_ = output;
  }

  void record(const UpscaleInputs& in) override {
    UpscaleConstants c{};
    c.src_srv = in.color_srv;
    c.dst_uav = in.output_uav;
    c.src_width = in.input.width;
    c.src_height = in.input.height;
    c.dst_width = in.output_extent.width;
    c.dst_height = in.output_extent.height;
    in.cl->SetPipelineState(pso_.Get());
    in.cl->SetComputeRoot32BitConstants(0, 16, &c, 0);
    in.cl->Dispatch((c.dst_width + 7) / 8, (c.dst_height + 7) / 8, 1);
  }

  vi::json::Value describe() const override {
    vi::json::Value d = vi::json::Value::object();
    d["filter"] = input_ == output_ ? "copy" : "bilinear";
    d["input_width"] = input_.width;
    d["input_height"] = input_.height;
    return d;
  }

 private:
  vi::gpu::ComPtr<ID3D12PipelineState> pso_;
  Extent input_{}, output_{};
};

const Registrar kRegistrar(FeatureKind::Upscaler, "native", [] { return std::make_unique<NativeUpscaler>(); },
                           FeatureTraits{.setting_value = "native",
                                         .description = "render_scale x output extent, bilinear (upscale_native_cs)"});

}  // namespace
}  // namespace vi::refrender
