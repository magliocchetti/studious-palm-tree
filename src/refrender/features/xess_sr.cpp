// IUpscaler "xess_sr" (upscaler=xess_sr): Intel XeSS-SR (XeSS SDK 3.0.2) temporal upscaling of the jittered scene.
//
// Lifecycle (xess_sr_developer_guide_english.md, "Programming Guide"): attach() creates the context
// (xessD3D12CreateContext, xess_d3d12.h:124) so input_extent() can return xessGetOptimalInputResolution (xess.h:269)
// for the xess_quality preset; init() builds the pipelines (xess_d3d12.h:143) and initialises (xess_d3d12.h:161);
// record() runs xessD3D12Execute (xess_d3d12.h:184) every frame; shutdown() destroys the context (xess.h:297).
//
// Input conventions (vi/refrender/feature.h UpscaleInputs) and how XeSS is told about them:
//  - motion = previous UV - current UV, unjittered, at the input extent; XeSS expects pixels from the current to the
//    previous frame (guide, "Motion Vectors"), so xessSetVelocityScale(input width, input height).
//  - jitter: the core shifts geometry by (+jx, +jy) input pixels (x right, y down; sim.cpp camera_for_frame), which is
//    the displacement XeSS's jitterOffset describes (guide, "Jitter": [2][0] += 2Jx/W, [2][1] -= 2Jy/H), so it is
//    passed unchanged with the default jitter scale of 1.
//  - depth: R32_TYPELESS (D32), 0 = near: the default (no XESS_INIT_FLAG_INVERTED_DEPTH).
//  - colour: R16G16B16A16_FLOAT linear HDR, exposure 1. XeSS fills the output alpha with 1.0 (guide, "Output").
// The core keeps colour/depth/motion in the shader-resource state, which includes NON_PIXEL_SHADER_RESOURCE as
// xess_d3d12_execute_params_t requires, and the output in UNORDERED_ACCESS. XeSS binds its own descriptor heap and
// root signature; the core re-binds its own after record().
#if defined(VI_REFRENDER_HAVE_XESS)

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "vi/core/log.h"
#include "vi/gpu/device.h"
#include "vi/refrender/feature.h"
#include "xess_sdk.h"

// After d3d12.h (vi/refrender/feature.h): the SDK headers' own includes are then no-ops.
#include <xess/xess.h>
#include <xess/xess_d3d12.h>

namespace vi::refrender {
namespace {

using vi::json::Value;
using xess_sdk::check;

constexpr const wchar_t* kDll = L"libxess.dll";

// settings.cpp "xess_quality" values -> every xess_quality_settings_t enumerator of xess.h.
constexpr std::pair<std::string_view, xess_quality_settings_t> kQualities[] = {
    {"ultra_performance", XESS_QUALITY_SETTING_ULTRA_PERFORMANCE},
    {"performance", XESS_QUALITY_SETTING_PERFORMANCE},
    {"balanced", XESS_QUALITY_SETTING_BALANCED},
    {"quality", XESS_QUALITY_SETTING_QUALITY},
    {"ultra_quality", XESS_QUALITY_SETTING_ULTRA_QUALITY},
    {"ultra_quality_plus", XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS},
    {"aa", XESS_QUALITY_SETTING_AA},
};

xess_quality_settings_t quality_of(const Settings& s) {
  const std::string& q = s.text("xess_quality");
  for (const auto& [name, value] : kQualities)
    if (name == q) return value;
  throw std::logic_error("xess_quality '" + q + "' has no XeSS preset");
}

void log_cb(const char* message, xess_logging_level_t level) {
  if (level >= XESS_LOGGING_LEVEL_WARNING) VI_WARN("XeSS-SR: %s", message ? message : "");
}

Value extent_json(const xess_2d_t& e) {
  Value v = Value::object();
  v["width"] = e.x;
  v["height"] = e.y;
  return v;
}

class XessUpscaler final : public IUpscaler {
 public:
  void attach(RenderServices& rs) override {
    lib_.emplace(kDll);
    get_version_ = lib_->get<decltype(&xessGetVersion)>("xessGetVersion");
    create_ = lib_->get<decltype(&xessD3D12CreateContext)>("xessD3D12CreateContext");
    destroy_ = lib_->get<decltype(&xessDestroyContext)>("xessDestroyContext");
    set_log_ = lib_->get<decltype(&xessSetLoggingCallback)>("xessSetLoggingCallback");
    optimal_ = lib_->get<decltype(&xessGetOptimalInputResolution)>("xessGetOptimalInputResolution");
    build_ = lib_->get<decltype(&xessD3D12BuildPipelines)>("xessD3D12BuildPipelines");
    init_ = lib_->get<decltype(&xessD3D12Init)>("xessD3D12Init");
    set_velocity_scale_ = lib_->get<decltype(&xessSetVelocityScale)>("xessSetVelocityScale");
    get_jitter_scale_ = lib_->get<decltype(&xessGetJitterScale)>("xessGetJitterScale");
    execute_ = lib_->get<decltype(&xessD3D12Execute)>("xessD3D12Execute");

    xess_version_t v{};
    check(get_version_(&v), "xessGetVersion");
    version_ = xess_sdk::version_string(v);
    xess_sdk::check_create(create_(rs.device().d3d(), &ctx_), "xessD3D12CreateContext");
    set_log_(ctx_, XESS_LOGGING_LEVEL_WARNING, &log_cb);
    quality_ = quality_of(rs.settings());
  }

  Extent input_extent(Extent output, const Settings&) const override {
    const xess_2d_t out{output.width, output.height};
    check(optimal_(ctx_, &out, quality_, &optimal_input_, &min_input_, &max_input_), "xessGetOptimalInputResolution");
    return {optimal_input_.x, optimal_input_.y};
  }

  bool wants_jitter() const override { return true; }

  void init(RenderServices&, Extent input, Extent output) override {
    xess_d3d12_init_params_t p{};
    p.outputResolution = {output.width, output.height};
    p.qualitySetting = quality_;
    p.initFlags = XESS_INIT_FLAG_NONE;
    p.creationNodeMask = 0;  // single adapter, as in the SDK sample
    p.visibleNodeMask = 0;
    check(build_(ctx_, nullptr, true, p.initFlags), "xessD3D12BuildPipelines");
    check(init_(ctx_, &p), "xessD3D12Init");
    check(set_velocity_scale_(ctx_, static_cast<float>(input.width), static_cast<float>(input.height)),
          "xessSetVelocityScale");
    check(get_jitter_scale_(ctx_, &jitter_scale_[0], &jitter_scale_[1]), "xessGetJitterScale");
  }

  void record(const UpscaleInputs& in) override {
    xess_d3d12_execute_params_t e{};
    e.pColorTexture = in.color;
    e.pVelocityTexture = in.motion;
    e.pDepthTexture = in.depth;
    e.pOutputTexture = in.output;
    e.jitterOffsetX = in.jitter_x;
    e.jitterOffsetY = in.jitter_y;
    e.exposureScale = 1.0f;
    e.resetHistory = in.reset ? 1u : 0u;
    e.inputWidth = in.input.width;
    e.inputHeight = in.input.height;
    check(execute_(ctx_, in.cl, &e), "xessD3D12Execute");
    ++executes_;
  }

  void shutdown() override {
    // The core calls this with the GPU idle, as xessDestroyContext requires.
    if (ctx_) check(destroy_(std::exchange(ctx_, nullptr)), "xessDestroyContext");
  }

  Value describe() const override {
    Value d = Value::object();
    d["version"] = version_;
    for (const auto& [name, value] : kQualities)
      if (value == quality_) d["quality"] = name;
    d["optimal_input"] = extent_json(optimal_input_);
    d["min_input"] = extent_json(min_input_);
    d["max_input"] = extent_json(max_input_);
    d["velocity_scale"] = "input extent (motion in UV units)";
    Value js = Value::array();
    js.push(static_cast<double>(jitter_scale_[0]));
    js.push(static_cast<double>(jitter_scale_[1]));
    d["jitter_scale"] = std::move(js);
    d["executes"] = executes_;
    return d;
  }

 private:
  std::optional<xess_sdk::Library> lib_;
  decltype(&xessGetVersion) get_version_ = nullptr;
  decltype(&xessD3D12CreateContext) create_ = nullptr;
  decltype(&xessDestroyContext) destroy_ = nullptr;
  decltype(&xessSetLoggingCallback) set_log_ = nullptr;
  decltype(&xessGetOptimalInputResolution) optimal_ = nullptr;
  decltype(&xessD3D12BuildPipelines) build_ = nullptr;
  decltype(&xessD3D12Init) init_ = nullptr;
  decltype(&xessSetVelocityScale) set_velocity_scale_ = nullptr;
  decltype(&xessGetJitterScale) get_jitter_scale_ = nullptr;
  decltype(&xessD3D12Execute) execute_ = nullptr;

  xess_context_handle_t ctx_ = nullptr;
  xess_quality_settings_t quality_ = XESS_QUALITY_SETTING_BALANCED;
  std::string version_;
  // Filled by input_extent() (const: the seam asks for the extent, XeSS answers with the whole range).
  mutable xess_2d_t optimal_input_{}, min_input_{}, max_input_{};
  float jitter_scale_[2]{};
  uint64_t executes_ = 0;
};

const Registrar kRegistrar(FeatureKind::Upscaler, "xess_sr", [] { return std::make_unique<XessUpscaler>(); },
                           FeatureTraits{.setting_value = "xess_sr",
                                         .probe = [] { return xess_sdk::dll_next_to_exe(kDll); },
                                         .description = "Intel XeSS-SR (XeSS SDK 3.0.2, libxess.dll), "
                                                        "xess_quality preset"});

}  // namespace
}  // namespace vi::refrender

#endif  // VI_REFRENDER_HAVE_XESS
