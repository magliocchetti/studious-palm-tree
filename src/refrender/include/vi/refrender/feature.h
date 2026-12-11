#pragma once
// Feature seams of the reference renderer: IUpscaler, IPresentPath, ILatencyHook, IStreamer, plus a registry.
//
// Every implementation lives in src/refrender/features/*.cpp, which CMake compiles into the OBJECT library
// vi_refrender_features (a static library would let the linker drop the registrar objects). Each file registers
// itself with a static Registrar:
//
//   static const vi::refrender::Registrar kReg(FeatureKind::Upscaler, "native",
//       [] { return std::make_unique<NativeUpscaler>(); }, {.setting_value = "native"});
//
// A registration maps one value of the kind's setting key to the implementation:
//   Upscaler    <- "upscaler"   (e.g. native, xess_sr)
//   PresentPath <- "frame_gen"  (off = plain DXGI present; on = a frame-generation present path)
//   LatencyHook <- "xell"       (off = null hook; on = a latency SDK)
//   Streamer    <- "streaming"  (off = null streamer; on = an asset streamer)
// The defaults need no SDK (features/native_upscaler.cpp, dxgi_present.cpp, null_latency.cpp, null_streamer.cpp); the
// SDK-backed xess_sr, xefg, xell and dstorage register the same way, without edits to core files, and the settings
// schema picks every registration up at run time.
//
// Lifecycle (renderer.cpp, setup() and run()), in this order:
//   device created -> IUpscaler::attach -> IUpscaler::input_extent -> core textures, root signature, PSOs ->
//   ILatencyHook::init -> IPresentPath::create_swap_chain (windowed only) -> IUpscaler::init -> IStreamer::start ->
//   frames -> GPU idle -> core releases its back buffers and waitable object -> IStreamer::stop ->
//   IPresentPath::shutdown -> IUpscaler::shutdown -> ILatencyHook::shutdown.
// The latency hook therefore exists before the swap chain and outlives it: XeSS-FG's proxy swap chain cannot be
// initialised without an XeLL context, and XeLL must be destroyed after XeSS-FG
// (third_party/xess/doc/xess_fg_developer_guide_english.md, "Connect with XeLL").
// When setup fails half-way, shutdown()/stop() is called only on features whose first lifecycle call
// (attach / init / create_swap_chain / start) was made - even if that call threw - so they must tolerate a
// partially initialised state.
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"
#include "vi/gpu/d3d12_common.h"
#include "vi/refrender/frame_record.h"
#include "vi/refrender/settings.h"

namespace vi::gpu {
class Device;
struct RootSignature;
}  // namespace vi::gpu

namespace vi::refrender {

const char* to_string(FeatureKind k);
// Setting key that selects features of kind k ("upscaler", "frame_gen", "xell", "streaming").
std::string_view setting_key(FeatureKind k);

struct Extent {
  uint32_t width = 0;
  uint32_t height = 0;
  friend bool operator==(const Extent&, const Extent&) = default;
};

// Built-in shaders of the core that features may reuse (bytecode embedded at build time).
enum class CoreShader : uint8_t { UpscaleNativeCS };

class ILatencyHook;

// Index into the shader-visible CBV/SRV/UAV heap (SM 6.6 ResourceDescriptorHeap[] index) plus its CPU handle.
struct DescriptorSlot {
  uint32_t index = 0;
  D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
};

// Services the core exposes to features (valid between feature init and shutdown). During IUpscaler::attach only
// device(), queue(), settings(), data_dir() and latency_hook() (not yet initialised) are usable: the root signature,
// the descriptor heap and the PSOs do not exist yet (allocate_descriptors throws GpuError then).
class RenderServices {
 public:
  virtual ~RenderServices() = default;
  virtual vi::gpu::Device& device() = 0;
  virtual ID3D12CommandQueue* queue() = 0;
  // The core's bindless root signature: [0] 16 x 32-bit root constants (b0), [1] root CBV (b1, frame constants),
  // [2] root SRV (t0, instances); static samplers s0 = linear clamp, s1 = point clamp;
  // CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED. Compute and graphics share it.
  virtual const vi::gpu::RootSignature& root_signature() = 0;
  // Compute PSO on the core root signature, honouring the pso_cache knob (library cache on/off/cold).
  virtual vi::gpu::ComPtr<ID3D12PipelineState> compute_pso(D3D12_SHADER_BYTECODE cs) = 0;
  virtual D3D12_SHADER_BYTECODE core_shader(CoreShader id) = 0;
  // Contiguous descriptors in the shader-visible heap (throws GpuError when the heap is exhausted).
  virtual DescriptorSlot allocate_descriptors(uint32_t count) = 0;
  virtual uint32_t descriptor_increment() const = 0;
  virtual const Settings& settings() const = 0;
  virtual std::filesystem::path data_dir() const = 0;  // vi::fs::data_dir() / "refrender"
  // The selected latency hook. A frame-generation present path connects to the latency SDK through it while
  // creating its swap chain (XeSS-FG: xefgSwapChainSetLatencyReduction(xefg, latency_hook().native_handle())).
  virtual ILatencyHook& latency_hook() = 0;
};

class IFeature {
 public:
  virtual ~IFeature() = default;
  // Free-form state for summary.json ("features").
  virtual vi::json::Value describe() const { return vi::json::Value::object(); }
};

// ---- IUpscaler -------------------------------------------------------------------------------------------------
// State contract around record(): colour, depth and motion are in the shader-resource state (legacy:
// PIXEL|NON_PIXEL_SHADER_RESOURCE; enhanced: LAYOUT_SHADER_RESOURCE) and the output is in UNORDERED_ACCESS; the
// implementation must leave them so. The core has already set the descriptor heap and the compute root signature;
// it re-binds both after record() returns.
struct UpscaleInputs {
  ID3D12GraphicsCommandList* cl = nullptr;
  ID3D12Resource* color = nullptr;   // R16G16B16A16_FLOAT, input extent (alpha 0 = background)
  ID3D12Resource* depth = nullptr;   // R32_TYPELESS (D32 depth, SRV as R32_FLOAT), input extent, 0 = near, 1 = far
  ID3D12Resource* motion = nullptr;  // R16G16_FLOAT, input extent: (previous uv - current uv) in UV units
  ID3D12Resource* output = nullptr;  // R16G16B16A16_FLOAT, output extent
  uint32_t color_srv = 0, depth_srv = 0, motion_srv = 0, output_uav = 0;  // ResourceDescriptorHeap indices
  Extent input, output_extent;
  float jitter_x = 0, jitter_y = 0;  // sub-pixel jitter applied to the projection, in input pixels
  bool reset = false;                // history invalid (first frame)
  uint32_t frame_id = 0;
};

class IUpscaler : public IFeature {
 public:
  // Called once, right after the device is created and before input_extent() (see RenderServices for what is
  // usable then). An SDK upscaler creates its context here so input_extent() can ask it for the input resolution:
  // XeSS needs a context from xessD3D12CreateContext (xess_d3d12.h:124) before xessGetOptimalInputResolution
  // (xess.h:269). Default: nothing.
  virtual void attach(RenderServices& rs) { (void)rs; }
  // Internal render extent for an output extent (the native upscaler uses render_scale).
  virtual Extent input_extent(Extent output, const Settings& s) const = 0;
  // True when the core must apply the Halton(2,3) projection jitter.
  virtual bool wants_jitter() const { return false; }
  virtual void init(RenderServices& rs, Extent input, Extent output) = 0;
  virtual void record(const UpscaleInputs& in) = 0;
  virtual void shutdown() {}
};

// ---- IPresentPath ----------------------------------------------------------------------------------------------
struct SwapChainParams {
  HWND hwnd = nullptr;
  uint32_t width = 0, height = 0;
  uint32_t buffer_count = 3;
  DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
  bool vsync = true;
  uint32_t max_frame_latency = 1;
};

// Per-present data: what a frame-generation path tags (XeSS-FG: xefgSwapChainD3D12TagFrameResource and
// xefgSwapChainTagFrameConstants). present() is called after this frame's command list was submitted on
// RenderServices::queue(). The core owns ONE copy of hudless_color/depth/motion: the next frame's command list,
// submitted before the next present(), overwrites them. A path that needs them past this call must copy them now
// (XeSS-FG: XEFG_SWAPCHAIN_RV_ONLY_NOW with a command list it submits on rs.queue() before Present), not tag them
// as valid until the next present.
struct PresentFrame {
  uint32_t frame_id = 0;
  bool vsync = true;
  // HUD-less colour, only when the path's wants_hudless_color() is true (nullptr otherwise): the tonemapped frame
  // without the frame-id HUD, in the back-buffer format (DXGI_FORMAT_R8G8B8A8_UNORM) at the output extent - XeSS-FG
  // requires the HUD-less texture to match the back buffer (xess_fg_developer_guide_english.md, "HUD-less Color").
  ID3D12Resource* hudless_color = nullptr;
  ID3D12Resource* depth = nullptr;   // R32_TYPELESS (SRV as R32_FLOAT), input extent, 0 = near, 1 = far
  ID3D12Resource* motion = nullptr;  // R16G16_FLOAT, input extent: (previous uv - current uv) in UV units
                                     // (multiply by the input extent for pixels)
  // State of hudless_color, depth and motion when present() runs, as a legacy resource state (what
  // xefg_swapchain_d3d12_resource_data_t::incomingState expects). With barriers=enhanced they are in
  // D3D12_BARRIER_LAYOUT_SHADER_RESOURCE, the layout this legacy state corresponds to. The path must leave them so.
  D3D12_RESOURCE_STATES resource_state =
      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  Extent input, output;
  // This frame's camera WITHOUT jitter. Storage is m[row][col] (row-major) for column vectors:
  // clip = projection * view * float4(world, 1). Transpose for row-vector conventions (DirectXMath, XeSS-FG
  // frame constants). Depth range 0 (near) .. 1 (far).
  float view[16]{};
  float projection[16]{};
  float jitter_x = 0, jitter_y = 0;  // projection jitter in input pixels (0 unless the upscaler wants jitter)
  bool reset = false;                // no valid history (first frame)
};

struct PresentOutcome {
  HRESULT hr = S_OK;              // Present's return value (DXGI_STATUS_OCCLUDED is a success code)
  uint32_t frames_presented = 1;  // frames this present put on screen (1 without frame generation)
};

class IPresentPath : public IFeature {
 public:
  // True when present() needs PresentFrame::hudless_color (frame generation). The core then also tonemaps each
  // frame into an extra back-buffer-format texture without the HUD; the default path pays nothing.
  virtual bool wants_hudless_color() const { return false; }
  // Creates the flip-model swap chain: FLIP_DISCARD, buffer_count buffers, FRAME_LATENCY_WAITABLE_OBJECT,
  // SetMaximumFrameLatency, ALLOW_TEARING only when !vsync and DXGI reports support. The latency hook is already
  // initialised (rs.latency_hook()).
  virtual void create_swap_chain(RenderServices& rs, const SwapChainParams& p) = 0;
  // Valid after create_swap_chain. The core reads back buffers, the waitable object and frame statistics from it.
  virtual IDXGISwapChain3* swap_chain() = 0;
  virtual bool tearing_enabled() const = 0;
  virtual PresentOutcome present(const PresentFrame& f) = 0;
  // Called with the GPU idle, after the core released its back-buffer references and the waitable object, and
  // before the latency hook's shutdown().
  virtual void shutdown() {}
};

// ---- ILatencyHook ----------------------------------------------------------------------------------------------
enum class LatencyMarker : uint8_t {
  SimulationStart, SimulationEnd, RenderSubmitStart, RenderSubmitEnd, PresentStart, PresentEnd
};

class ILatencyHook : public IFeature {
 public:
  // Called before the swap chain exists (the present path may need this hook's SDK context to create it; XeLL
  // only needs the device: xellD3D12CreateContext, xell_d3d12.h:28). Headless runs have no swap chain at all.
  virtual void init(RenderServices& rs) = 0;
  virtual void sleep(uint32_t frame_id) { (void)frame_id; }  // before the simulation of frame_id
  virtual void marker(LatencyMarker m, uint32_t frame_id) { (void)m; (void)frame_id; }
  // Called once per frame after present: may fill xell_* of any measured record (reports lag behind).
  virtual void poll(FrameRecordView records) { (void)records; }
  // The SDK context (e.g. an xell_context_handle_t) a frame-generation present path connects to; nullptr when the
  // hook has none. Valid between init() and shutdown().
  virtual void* native_handle() const { return nullptr; }
  // True when init() took over the frame_cap_hz setting (XeLL applies it through xellSetSleepMode): the core then
  // runs no limiter of its own. Read once, right after init().
  virtual bool limits_frame_rate() const { return false; }
  // Called last, after the present path's shutdown() (XeLL must outlive XeSS-FG).
  virtual void shutdown() {}
};

// ---- IStreamer -------------------------------------------------------------------------------------------------
class IStreamer : public IFeature {
 public:
  virtual void start(RenderServices& rs) = 0;
  virtual void frame(uint32_t frame_id) { (void)frame_id; }  // once per frame, before the simulation
  virtual void stop() {}
};

// ---- registry --------------------------------------------------------------------------------------------------
struct FeatureAvailability {
  bool available = true;
  std::string reason;  // why not (empty when available)
};

struct SettingRequirement {
  std::string key;    // e.g. "xell"
  std::string value;  // e.g. "on"
};

struct FeatureTraits {
  std::string setting_value;                 // value of setting_key(kind) that selects it (default: the name)
  std::vector<SettingRequirement> requirements;  // other settings that must hold when it is selected
  std::function<FeatureAvailability()> probe;  // cheap availability check (DLL present, ...); null = available
  std::string description;
};

using FeatureFactory = std::function<std::unique_ptr<IFeature>()>;

struct FeatureRegistration {
  FeatureKind kind{};
  std::string name;
  FeatureFactory factory;
  FeatureTraits traits;
  FeatureAvailability availability() const;
};

// Registers a feature. Returns false (and registers nothing) when the kind already has a feature with this name
// or with this setting value.
bool register_feature(FeatureKind kind, std::string_view name, FeatureFactory factory, FeatureTraits traits = {});

struct Registrar {
  Registrar(FeatureKind kind, std::string_view name, FeatureFactory factory, FeatureTraits traits = {});
  bool registered = false;
};

// Snapshot of every registration, sorted by (kind, setting value).
std::vector<const FeatureRegistration*> registered_features();
std::vector<const FeatureRegistration*> registered_features(FeatureKind kind);
const FeatureRegistration* find_feature(FeatureKind kind, std::string_view setting_value);
const FeatureRegistration* find_feature_by_name(FeatureKind kind, std::string_view name);

// The registration selected by settings `s` for `kind`. Throws FeatureUnavailableError when the value is not
// registered or not available.
const FeatureRegistration& selected_feature(FeatureKind kind, const Settings& s);

// Creates the selected feature as interface T (FeatureUnavailableError on a missing registration, std::logic_error
// when the factory returns another interface).
template <class T>
std::unique_ptr<T> create_selected(FeatureKind kind, const Settings& s) {
  const FeatureRegistration& reg = selected_feature(kind, s);
  std::unique_ptr<IFeature> f = reg.factory ? reg.factory() : nullptr;
  T* typed = dynamic_cast<T*>(f.get());
  if (!typed) throw std::logic_error("refrender: feature '" + reg.name + "' does not implement its kind's interface");
  f.release();
  return std::unique_ptr<T>(typed);
}

}  // namespace vi::refrender
