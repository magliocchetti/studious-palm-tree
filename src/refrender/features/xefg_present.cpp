// IPresentPath "xefg" (frame_gen=on, requires xell=on): Intel XeSS-FG proxy swap chain (XeSS SDK 3.0.2)
// (xess_fg_developer_guide_english.md).
//
// create_swap_chain(): context (xefgSwapChainD3D12CreateContext, xefg_swapchain_d3d12.h:120), connection to the XeLL
// context the latency hook already created (xefgSwapChainSetLatencyReduction, xefg_swapchain.h:431; the proxy fails to
// initialise without it), proxy swap chain from the same description the DXGI path uses
// (xefgSwapChainD3D12InitFromSwapChainDesc, xefg_swapchain_d3d12.h:216), proxy pointer
// (xefgSwapChainD3D12GetSwapChainPtr, :232), interpolation on (xefgSwapChainSetEnabled, xefg_swapchain.h:377).
//
// present(): the core owns one copy of the HUD-less colour, depth and motion and overwrites them with the next frame's
// command list, so all three are tagged XEFG_SWAPCHAIN_RV_ONLY_NOW (xefgSwapChainD3D12TagFrameResource, :255): XeSS-FG
// records copies into a command list of ours, submitted on the core queue before Present ("Resource Tagging"). Then
// the frame constants (xefgSwapChainTagFrameConstants, xefg_swapchain.h:365), the present id
// (xefgSwapChainSetPresentId, :390) = the core frame id = the XeLL frame id, Present, and
// xefgSwapChainGetLastPresentStatus (:401), whose framesPresented (:303) is the ground truth for generated frames.
// GetFrameStatistics / GetLastPresentCount on the proxy are forwarded to the native swap chain and count generated
// frames too ("Implementation Details").
//
// Conventions: PresentFrame matrices are m[row][col] for column vectors; XeSS-FG takes the DirectXMath row-vector
// layout (the guide fills viewMatrix from XMFLOAT4X4), i.e. the transpose. Motion is previous UV - current UV at the
// input extent, so the motion-vector scale is the input extent (pixels, "Motion Vectors"); depth 0 = near (no
// INVERTED_DEPTH flag); jitter is passed in input pixels as for XeSS-SR.
#if defined(VI_REFRENDER_HAVE_XESS)

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "vi/core/log.h"
#include "vi/gpu/device.h"
#include "vi/refrender/feature.h"
#include "xess_sdk.h"

// After d3d12.h / dxgi1_6.h (vi/refrender/feature.h): xefg_swapchain_d3d12.h includes them inside its extern "C"
// block, which their include guards then turn into no-ops.
#include <xess_fg/xefg_swapchain.h>
#include <xess_fg/xefg_swapchain_d3d12.h>

namespace vi::refrender {
namespace {

using vi::gpu::ComPtr;
using vi::json::Value;
using xess_sdk::check;

constexpr const wchar_t* kDll = L"libxess_fg.dll";
// Tagging command lists in flight: one per frame the core can have queued (its kSlots).
constexpr uint32_t kTagSlots = 3;
// The settings schema has no generated-frame-count key: the stand-in runs the classic one-generated-frame mode.
constexpr uint32_t kInterpolatedFrames = 1;

void log_cb(const char* message, xefg_swapchain_logging_level_t level, void*) {
  if (level >= XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING) VI_WARN("XeSS-FG: %s", message ? message : "");
}

void transpose(const float (&m)[16], float (&out)[16]) {
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) out[c * 4 + r] = m[r * 4 + c];
}

class XefgPresent final : public IPresentPath {
 public:
  bool wants_hudless_color() const override { return true; }

  void create_swap_chain(RenderServices& rs, const SwapChainParams& p) override {
    void* xell = rs.latency_hook().native_handle();
    if (!xell) throw SettingsError("frame_gen=on needs the XeLL latency hook (xell=on)");

    lib_.emplace(kDll);
    get_version_ = lib_->get<decltype(&xefgSwapChainGetVersion)>("xefgSwapChainGetVersion");
    create_ = lib_->get<decltype(&xefgSwapChainD3D12CreateContext)>("xefgSwapChainD3D12CreateContext");
    destroy_ = lib_->get<decltype(&xefgSwapChainDestroy)>("xefgSwapChainDestroy");
    set_log_ = lib_->get<decltype(&xefgSwapChainSetLoggingCallback)>("xefgSwapChainSetLoggingCallback");
    set_latency_ = lib_->get<decltype(&xefgSwapChainSetLatencyReduction)>("xefgSwapChainSetLatencyReduction");
    get_props_ = lib_->get<decltype(&xefgSwapChainGetProperties)>("xefgSwapChainGetProperties");
    init_desc_ =
        lib_->get<decltype(&xefgSwapChainD3D12InitFromSwapChainDesc)>("xefgSwapChainD3D12InitFromSwapChainDesc");
    get_sc_ = lib_->get<decltype(&xefgSwapChainD3D12GetSwapChainPtr)>("xefgSwapChainD3D12GetSwapChainPtr");
    set_enabled_ = lib_->get<decltype(&xefgSwapChainSetEnabled)>("xefgSwapChainSetEnabled");
    tag_resource_ = lib_->get<decltype(&xefgSwapChainD3D12TagFrameResource)>("xefgSwapChainD3D12TagFrameResource");
    tag_constants_ = lib_->get<decltype(&xefgSwapChainTagFrameConstants)>("xefgSwapChainTagFrameConstants");
    set_present_id_ = lib_->get<decltype(&xefgSwapChainSetPresentId)>("xefgSwapChainSetPresentId");
    status_ = lib_->get<decltype(&xefgSwapChainGetLastPresentStatus)>("xefgSwapChainGetLastPresentStatus");

    xefg_swapchain_version_t v{};
    check(get_version_(&v), "xefgSwapChainGetVersion");
    version_ = xess_sdk::version_string(v);
    xess_sdk::check_create(create_(rs.device().d3d(), &ctx_), "xefgSwapChainD3D12CreateContext");
    set_log_(ctx_, XEFG_SWAPCHAIN_LOGGING_LEVEL_WARNING, &log_cb, nullptr);
    check(set_latency_(ctx_, xell), "xefgSwapChainSetLatencyReduction");
    xefg_swapchain_properties_t props{};
    check(get_props_(ctx_, &props), "xefgSwapChainGetProperties");  // before init: maxSupportedInterpolations only
    max_supported_interpolations_ = props.maxSupportedInterpolations;

    // Same swap-chain rules as the DXGI path (dxgi_present.cpp).
    ComPtr<IDXGIFactory5> f5;
    VI_GPU_CHECK(rs.device().factory()->QueryInterface(IID_PPV_ARGS(&f5)));
    BOOL tearing = FALSE;
    if (FAILED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing))) tearing = FALSE;
    tearing_ = !p.vsync && tearing != FALSE;
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = p.width;
    sd.Height = p.height;
    sd.Format = p.format;
    sd.SampleDesc = {1, 0};
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = p.buffer_count;
    sd.Scaling = DXGI_SCALING_STRETCH;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);

    xefg_swapchain_d3d12_init_params_t ip{};
    ip.pApplicationSwapChain = nullptr;  // must be null for InitFromSwapChainDesc
    ip.initFlags = XEFG_SWAPCHAIN_INIT_FLAG_NONE;
    ip.maxInterpolatedFrames = kInterpolatedFrames;
    ip.uiMode = XEFG_SWAPCHAIN_UI_MODE_AUTO;
    check(init_desc_(ctx_, p.hwnd, &sd, nullptr, rs.queue(), rs.device().factory(), &ip),
          "xefgSwapChainD3D12InitFromSwapChainDesc");
    check(get_sc_(ctx_, IID_PPV_ARGS(&sc_)), "xefgSwapChainD3D12GetSwapChainPtr");
    f5->MakeWindowAssociation(p.hwnd, DXGI_MWA_NO_ALT_ENTER);
    max_latency_ = std::clamp<uint32_t>(p.max_frame_latency, 1, 16);
    VI_GPU_CHECK(sc_->SetMaximumFrameLatency(max_latency_));

    queue_ = &rs.device().queue();
    for (auto& t : tags_) {
      t.ctx = std::make_unique<vi::gpu::CommandContext>(rs.device().d3d(), D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                        L"refrender.xefg_tags");
      t.ctx->close();
    }
    // XeLL low-latency mode is already on (xell_latency.cpp), as enabling frame generation requires.
    check(set_enabled_(ctx_, 1), "xefgSwapChainSetEnabled");
  }

  IDXGISwapChain3* swap_chain() override { return sc_.Get(); }
  bool tearing_enabled() const override { return tearing_; }

  PresentOutcome present(const PresentFrame& f) override {
    if (!f.hudless_color || !f.depth || !f.motion)
      throw std::logic_error("xefg: the core sent no HUD-less colour, depth or motion");
    TagSlot& t = tags_[f.frame_id % kTagSlots];
    queue_->wait(t.fence);
    t.ctx->reset();
    tag(t, XEFG_SWAPCHAIN_RES_HUDLESS_COLOR, f.hudless_color, f.output, f);
    tag(t, XEFG_SWAPCHAIN_RES_DEPTH, f.depth, f.input, f);
    tag(t, XEFG_SWAPCHAIN_RES_MOTION_VECTOR, f.motion, f.input, f);
    t.fence = queue_->execute(*t.ctx);  // the RV_ONLY_NOW copies run before the next frame overwrites the inputs

    xefg_swapchain_frame_constant_data_t c{};
    transpose(f.view, c.viewMatrix);
    transpose(f.projection, c.projectionMatrix);
    c.jitterOffsetX = f.jitter_x;
    c.jitterOffsetY = f.jitter_y;
    c.motionVectorScaleX = static_cast<float>(f.input.width);
    c.motionVectorScaleY = static_cast<float>(f.input.height);
    c.resetHistory = f.reset ? 1u : 0u;
    c.frameRenderTime = 0;  // optional, only read on non-Intel GPUs ("Frame Constants")
    check(tag_constants_(ctx_, f.frame_id, &c), "xefgSwapChainTagFrameConstants");
    check(set_present_id_(ctx_, f.frame_id), "xefgSwapChainSetPresentId");

    PresentOutcome o;
    o.hr = sc_->Present(f.vsync ? 1u : 0u, (!f.vsync && tearing_) ? DXGI_PRESENT_ALLOW_TEARING : 0u);
    xefg_swapchain_present_status_t st{};
    check(status_(ctx_, &st), "xefgSwapChainGetLastPresentStatus");
    o.frames_presented = st.framesPresented;
    ++presents_;
    frames_presented_ += st.framesPresented;
    if (st.framesPresented > 1) ++presents_with_generated_;
    if (st.frameGenResult > XEFG_SWAPCHAIN_RESULT_SUCCESS) ++frame_gen_warnings_;
    if (st.frameGenResult < XEFG_SWAPCHAIN_RESULT_SUCCESS) {
      ++frame_gen_errors_;
      last_frame_gen_error_ = static_cast<int>(st.frameGenResult);
    }
    return o;
  }

  void shutdown() override {
    // GPU idle and the core's back buffers released ("Shutdown": no outstanding proxy references); XeLL still alive.
    sc_.Reset();
    for (auto& t : tags_) t.ctx.reset();
    if (ctx_) check(destroy_(std::exchange(ctx_, nullptr)), "xefgSwapChainDestroy");
  }

  Value describe() const override {
    Value d = Value::object();
    d["version"] = version_;
    d["max_supported_interpolations"] = max_supported_interpolations_;
    d["interpolated_frames"] = kInterpolatedFrames;
    d["tearing"] = tearing_;
    d["max_frame_latency"] = max_latency_;
    d["presents"] = presents_;
    d["frames_presented"] = frames_presented_;
    d["presents_with_generated_frames"] = presents_with_generated_;
    d["frame_gen_warnings"] = frame_gen_warnings_;
    d["frame_gen_errors"] = frame_gen_errors_;
    d["last_frame_gen_error"] = last_frame_gen_error_ ? Value(*last_frame_gen_error_) : Value(nullptr);
    return d;
  }

 private:
  struct TagSlot {
    std::unique_ptr<vi::gpu::CommandContext> ctx;
    uint64_t fence = 0;
  };

  void tag(TagSlot& t, xefg_swapchain_resource_type_t type, ID3D12Resource* res, Extent size, const PresentFrame& f) {
    xefg_swapchain_d3d12_resource_data_t r{};
    r.type = type;
    r.validity = XEFG_SWAPCHAIN_RV_ONLY_NOW;
    r.resourceBase = {0, 0};
    r.resourceSize = {size.width, size.height};
    r.pResource = res;
    r.incomingState = f.resource_state;
    check(tag_resource_(ctx_, t.ctx->list(), f.frame_id, &r), "xefgSwapChainD3D12TagFrameResource");
  }

  std::optional<xess_sdk::Library> lib_;
  decltype(&xefgSwapChainGetVersion) get_version_ = nullptr;
  decltype(&xefgSwapChainD3D12CreateContext) create_ = nullptr;
  decltype(&xefgSwapChainDestroy) destroy_ = nullptr;
  decltype(&xefgSwapChainSetLoggingCallback) set_log_ = nullptr;
  decltype(&xefgSwapChainSetLatencyReduction) set_latency_ = nullptr;
  decltype(&xefgSwapChainGetProperties) get_props_ = nullptr;
  decltype(&xefgSwapChainD3D12InitFromSwapChainDesc) init_desc_ = nullptr;
  decltype(&xefgSwapChainD3D12GetSwapChainPtr) get_sc_ = nullptr;
  decltype(&xefgSwapChainSetEnabled) set_enabled_ = nullptr;
  decltype(&xefgSwapChainD3D12TagFrameResource) tag_resource_ = nullptr;
  decltype(&xefgSwapChainTagFrameConstants) tag_constants_ = nullptr;
  decltype(&xefgSwapChainSetPresentId) set_present_id_ = nullptr;
  decltype(&xefgSwapChainGetLastPresentStatus) status_ = nullptr;

  xefg_swapchain_handle_t ctx_ = nullptr;
  ComPtr<IDXGISwapChain3> sc_;
  vi::gpu::CommandQueue* queue_ = nullptr;
  std::array<TagSlot, kTagSlots> tags_;
  std::string version_;
  uint32_t max_supported_interpolations_ = 0;
  bool tearing_ = false;
  uint32_t max_latency_ = 1;
  uint64_t presents_ = 0, frames_presented_ = 0, presents_with_generated_ = 0;
  uint64_t frame_gen_warnings_ = 0, frame_gen_errors_ = 0;
  std::optional<int> last_frame_gen_error_;
};

const Registrar kRegistrar(FeatureKind::PresentPath, "xefg", [] { return std::make_unique<XefgPresent>(); },
                           FeatureTraits{.setting_value = "on",
                                         .requirements = {{"xell", "on"}},
                                         .probe = [] { return xess_sdk::dll_next_to_exe(kDll); },
                                         .description = "Intel XeSS-FG proxy swap chain (XeSS SDK 3.0.2, "
                                                        "libxess_fg.dll), one generated frame per rendered frame; "
                                                        "requires xell=on"});

}  // namespace
}  // namespace vi::refrender

#endif  // VI_REFRENDER_HAVE_XESS
