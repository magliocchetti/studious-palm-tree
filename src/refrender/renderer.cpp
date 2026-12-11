#include "vi/refrender/renderer.h"

#include <windows.h>
// After windows.h: DwmFlush (await_final_present).
#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <system_error>

#include "barriers.h"
#include "markers.h"
#include "ref_shaders.h"
#include "self_policy.h"
#include "shader_runtime.h"
#include "vi/core/frame_stats.h"
#include "vi/core/fs.h"
#include "vi/core/log.h"
#include "vi/core/sha256.h"
#include "vi/core/timer.h"
#include "vi/gpu/caps.h"
#include "vi/gpu/device.h"
#include "vi/gpu/kernels.h"
#include "vi/gpu/pso_cache.h"
#include "vi/gpu/shaders.h"
#include "vi/gpu/uma_allocator.h"
#include "vi/refrender/feature.h"
#include "vi/refrender/sim.h"
#include "vi/runtime/thread_policy.h"
#include "window.h"

namespace vi::refrender {

namespace {

using detail::Use;
using vi::gpu::ComPtr;
using vi::gpu::GpuError;
using vi::json::Value;

constexpr uint32_t kSlots = 3;                // frames in flight: command allocators, timestamp + readback slots
constexpr uint32_t kSwapBuffers = 3;
constexpr uint32_t kDescriptorCapacity = 256;  // shader-visible CBV/SRV/UAV heap (features allocate from it too)
constexpr uint32_t kRtvCapacity = 16;
constexpr uint32_t kCalibrationInterval = 600;  // frames between GetClockCalibration samples
constexpr DXGI_FORMAT kOutputFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr DXGI_FORMAT kSceneFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT kMotionFormat = DXGI_FORMAT_R16G16_FLOAT;
// Background colour: exactly representable as UNORM8 (k/255 round-trips), so the output corners equal it bit-exactly.
constexpr uint8_t kBackground[3] = {16, 24, 40};
constexpr uint32_t kSaltProbe = 0xFFFFFFFFu;

// ---- root-constant / CBV layouts (mirror the HLSL structs; 16 dwords each) ----------------------------------
struct FrameConstants {
  float view_proj[16];
  float view_proj_nojit[16];
  float prev_view_proj[16];
  float camera_pos[4];
  float light_dir[4];
  float params[4];
  float jitter[4];
};
static_assert(sizeof(FrameConstants) == 256);

struct SceneConstants {
  uint32_t shading_iterations, salt_probe, object_count, pad[13];
};
struct ParticleConstants {
  uint32_t count, seed, density_uav, width, height, pad[11];
};
struct TonemapConstants {
  uint32_t color_srv, density_srv, out_width, out_height, in_width, in_height, pad0, pad1;
  float background[4];
  float glow[4];
};
struct DigitsConstants {
  uint32_t value, num_digits, origin_x, origin_y, cell_w, cell_h, gap, pad0;
  float fg[4];
  float bg[4];
};
static_assert(sizeof(SceneConstants) == 64 && sizeof(ParticleConstants) == 64 && sizeof(TonemapConstants) == 64 &&
              sizeof(DigitsConstants) == 64);

struct Texture {
  ComPtr<ID3D12Resource> res;
  Use use = Use::Common;
  uint32_t srv = 0, uav = 0;
  D3D12_CPU_DESCRIPTOR_HANDLE rtv{}, dsv{};
};

struct Calibration {
  uint64_t frame = 0;
  uint64_t gpu = 0;
  int64_t qpc = 0;
  bool valid = false;
};

struct HudBox {
  uint32_t x = 0, y = 0, w = 0, h = 0;
  DigitsConstants c{};
};

void copy_mat(const Mat4& m, float out[16]) {
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) out[r * 4 + c] = m[r][c];
}

std::string hr_hex(HRESULT hr) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "0x%08X", static_cast<unsigned>(hr));
  return buf;
}

Value extent_json(Extent e) {
  Value v = Value::object();
  v["width"] = e.width;
  v["height"] = e.height;
  return v;
}

std::filesystem::path exe_dir() {
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return {};
    if (n < buf.size()) {
      buf.resize(n);
      break;
    }
    buf.resize(buf.size() * 2);
  }
  return std::filesystem::path(buf).parent_path();
}

// Replaces the executable directory and the user-profile prefix in every string of `v` with placeholders, so
// summary.json never carries an absolute per-user path.
void redact_paths(Value& v, const std::string& exe, const std::string& profile) {
  auto lower = [](std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
  };
  if (const std::string* s = v.as_string()) {
    const std::string ls = lower(*s);
    for (const auto& [prefix, tag] : {std::pair<std::string, const char*>{exe, "<exe_dir>"},
                                      std::pair<std::string, const char*>{profile, "<user_profile>"}}) {
      if (!prefix.empty() && ls.rfind(lower(prefix), 0) == 0) {
        v = Value(std::string(tag) + s->substr(prefix.size()));
        return;
      }
    }
    return;
  }
  if (vi::json::Array* a = v.mutable_array())
    for (Value& e : *a) redact_paths(e, exe, profile);
  if (vi::json::Object* o = v.mutable_object())
    for (auto& [k, e] : *o) redact_paths(e, exe, profile);
}

std::string env_utf8(const wchar_t* name) {
  wchar_t buf[1024];
  const DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
  if (n == 0 || n >= std::size(buf)) return {};
  return vi::to_utf8(std::wstring_view(buf, n));
}

Value stats_json(const std::vector<double>& v) { return vi::stats::to_json(vi::stats::compute_frame_time_stats(v)); }

uint32_t decimal_digits(uint32_t v) {
  uint32_t n = 1;
  while (v >= 10) {
    v /= 10;
    ++n;
  }
  return n;
}

// ------------------------------------------------------------------------------------------------------------------
class Renderer final : public RenderServices {
 public:
  explicit Renderer(const RunOptions& o) : opt_(o), s_(o.settings) {}
  ~Renderer() override { wait_idle_noexcept(); }

  RunResult run();

  // ---- RenderServices ----
  vi::gpu::Device& device() override { return *dev_; }
  ID3D12CommandQueue* queue() override { return dev_->queue().get(); }
  const vi::gpu::RootSignature& root_signature() override { return rs_; }
  ComPtr<ID3D12PipelineState> compute_pso(D3D12_SHADER_BYTECODE cs) override {
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = rs_.get();
    d.CS = cs;
    d.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
    if (pso_cache_) return pso_cache_->get_compute(d, rs_.hash);
    ComPtr<ID3D12PipelineState> pso;
    VI_GPU_CHECK(dev_->d3d()->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso)));
    ++direct_pso_creates_;
    return pso;
  }
  D3D12_SHADER_BYTECODE core_shader(CoreShader id) override {
    switch (id) {
      case CoreShader::UpscaleNativeCS: return detail::ref_shader(detail::RefShader::UpscaleNativeCS);
    }
    return {};
  }
  DescriptorSlot allocate_descriptors(uint32_t count) override {
    if (!srv_heap_) throw GpuError("refrender: the descriptor heap does not exist yet (IUpscaler::attach)", E_FAIL);
    if (count == 0 || srv_next_ + count > kDescriptorCapacity)
      throw GpuError("refrender: shader-visible descriptor heap exhausted", E_OUTOFMEMORY);
    DescriptorSlot s;
    s.index = srv_next_;
    s.cpu = srv_heap_->GetCPUDescriptorHandleForHeapStart();
    s.cpu.ptr += static_cast<SIZE_T>(srv_next_) * srv_inc_;
    srv_next_ += count;
    return s;
  }
  uint32_t descriptor_increment() const override { return srv_inc_; }
  const Settings& settings() const override { return s_; }
  std::filesystem::path data_dir() const override { return vi::fs::data_dir() / "refrender"; }
  ILatencyHook& latency_hook() override { return *latency_; }

 private:
  void setup();
  void create_root_signature();
  void create_heaps();
  Texture create_texture(const wchar_t* name, DXGI_FORMAT format, Extent e, D3D12_RESOURCE_FLAGS flags,
                         const D3D12_CLEAR_VALUE* clear);
  void create_textures();
  void create_psos();
  void create_swap_chain();
  void create_headless_target();
  void create_timing();
  ComPtr<ID3D12PipelineState> graphics_pso(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d);
  D3D12_CPU_DESCRIPTOR_HANDLE alloc_rtv();
  void calibrate(uint64_t frame);
  int64_t gpu_to_qpc(uint64_t gpu, const Calibration& c) const;

  void loop();
  void frame(uint64_t f);
  void record(uint32_t slot, uint64_t f, D3D12_GPU_VIRTUAL_ADDRESS instances, D3D12_GPU_VIRTUAL_ADDRESS frame_cb);
  void bind_common(ID3D12GraphicsCommandList* cl, D3D12_GPU_VIRTUAL_ADDRESS frame_cb,
                   D3D12_GPU_VIRTUAL_ADDRESS instances);
  HudBox hud_box(uint32_t frame_id) const;
  void harvest(uint32_t slot);
  void drain();
  void await_final_present();
  void wait_idle_noexcept();
  uint64_t pso_misses_total() const { return pso_cache_ ? pso_cache_->misses() : direct_pso_creates_; }

  void fail(int code, const std::string& reason, const std::string& msg);
  // fail(), except that a removed device always maps to exit 3 whatever exception surfaced it.
  void fail_checking_removal(int code, const std::string& msg);
  Value build_summary();
  void write_outputs();

  const RunOptions& opt_;
  Settings s_;
  RunResult result_;
  std::string exit_reason_ = "completed";

  // Decoded settings.
  bool headless_ = false;
  bool enhanced_ = true;
  uint32_t object_count_ = 0, shading_iterations_ = 0, particle_count_ = 0, path_frames_ = 1800, seed_ = 1;
  bool vsync_ = true;
  int64_t cap_period_ticks_ = 0;

  Value self_policy_;
  // Declaration order is destruction order reversed: the device outlives everything, the window outlives the swap
  // chain (present_), and the PSO cache outlives every PSO (its library backs them), including features' PSOs.
  std::unique_ptr<vi::gpu::Device> dev_;
  std::optional<detail::Window> window_;
  std::unique_ptr<vi::gpu::PsoCache> pso_cache_;
  Value pso_info_ = Value::object();
  uint64_t direct_pso_creates_ = 0;
  vi::gpu::RootSignature rs_;
  ComPtr<ID3D12DescriptorHeap> srv_heap_, rtv_heap_, dsv_heap_;
  uint32_t srv_inc_ = 0, rtv_inc_ = 0, srv_next_ = 0, rtv_next_ = 0;
  Extent output_{}, internal_{};
  Texture scene_color_, motion_, depth_, density_, upscaled_, headless_target_;
  Texture hudless_;  // RGBA8 output extent, tonemapped without the HUD (only when the present path asks for it)
  std::vector<Texture> back_buffers_;
  std::vector<uint8_t> scene_ps_runtime_;
  ComPtr<ID3D12PipelineState> pso_scene_, pso_particles_, pso_particles_clear_, pso_tonemap_, pso_digits_;
  std::unique_ptr<IUpscaler> upscaler_;
  std::unique_ptr<IPresentPath> present_;
  std::unique_ptr<ILatencyHook> latency_;
  std::unique_ptr<IStreamer> streamer_;
  std::string upscaler_name_, present_name_, latency_name_, streamer_name_;
  // Set right before the feature's first lifecycle call (attach / init / create_swap_chain / start): only those
  // features get shutdown() / stop() when setup fails half-way.
  bool upscaler_live_ = false, latency_live_ = false, present_live_ = false, streamer_live_ = false;
  bool jitter_ = false;

  vi::UniqueHandle waitable_;
  bool frame_slot_held_ = false;
  uint64_t waitable_timeouts_ = 0, occluded_presents_ = 0, stats_failures_ = 0;
  HRESULT last_stats_hr_ = S_OK;
  Value swap_chain_info_;

  std::vector<std::unique_ptr<vi::gpu::CommandContext>> ctx_;
  std::array<uint64_t, kSlots> slot_fence_{};
  std::array<int64_t, kSlots> slot_frame_{-1, -1, -1};
  std::array<size_t, kSlots> slot_calib_{};
  ComPtr<ID3D12QueryHeap> query_heap_;
  ComPtr<ID3D12Resource> ts_readback_;
  std::vector<ComPtr<ID3D12Resource>> image_readback_;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT image_fp_{};
  uint64_t gpu_freq_ = 0;
  std::vector<Calibration> calibrations_;

  std::unique_ptr<vi::gpu::UmaAllocator> uma_;
  std::unique_ptr<vi::gpu::FrameRing> ring_;
  std::unique_ptr<Simulator> sim_;
  std::vector<Instance> instances_;
  uint64_t last_chain_ = 0;
  std::unique_ptr<detail::PmMarkers> markers_;

  std::vector<FrameRecord> records_;
  uint64_t frames_rendered_ = 0;
  uint64_t measured_end_frame_ = UINT64_MAX;  // first frame id after the measured ones (post-roll from here)
  uint64_t post_roll_rendered_ = 0;
  Value final_present_;  // await_final_present() outcome (summary present.final_present)
  int64_t run_start_qpc_ = 0, measured_start_qpc_ = 0, measured_end_qpc_ = 0;
  int64_t next_deadline_ = 0;

  std::unique_ptr<vi::Sha256> instance_sha_;
  std::unique_ptr<vi::Sha256> image_chain_;
  std::string last_image_sha_;
  std::vector<uint8_t> last_image_;
};

// ---- setup -------------------------------------------------------------------------------------------------------
void Renderer::setup() {
  validate_features(s_);
  headless_ = opt_.mode == RunMode::Headless;
  enhanced_ = s_.text("barriers") == "enhanced";
  object_count_ = static_cast<uint32_t>(s_.integer("object_count"));
  shading_iterations_ = static_cast<uint32_t>(s_.integer("shading_iterations"));
  particle_count_ = static_cast<uint32_t>(s_.integer("particle_count"));
  path_frames_ = static_cast<uint32_t>(s_.integer("path_frames"));
  seed_ = static_cast<uint32_t>(s_.integer("seed"));
  vsync_ = s_.integer("vsync") != 0;
  if (const int64_t hz = s_.integer("frame_cap_hz"); hz > 0) cap_period_ticks_ = vi::qpc_frequency() / hz;
  if (headless_ && opt_.bench_frames == 0 && opt_.bench_loops == 0)
    throw RefrenderError(kExitUsage, "headless runs need a frame count");
  if (opt_.bench_frames && opt_.bench_loops)
    throw RefrenderError(kExitUsage, "bench_frames and bench_loops are mutually exclusive");
  if (opt_.bench_frames > kMaxBenchFrames || opt_.bench_loops > kMaxBenchLoops)
    throw RefrenderError(kExitUsage, "frame count out of range");
  // !(x >= 0) also rejects NaN; an unbounded value would overflow the QPC tick conversion (immediate "timeout").
  if (!(opt_.max_seconds >= 0) || opt_.max_seconds > kMaxRunSeconds)
    throw RefrenderError(kExitUsage, "max_seconds out of range");
  if (opt_.post_roll_frames > kMaxPostRollFrames) throw RefrenderError(kExitUsage, "post_roll_frames out of range");
  if (headless_ && (opt_.headless_width == 0 || opt_.headless_height == 0 || opt_.headless_width > 16384 ||
                    opt_.headless_height > 16384))
    throw RefrenderError(kExitUsage, "invalid headless size");

  self_policy_ = detail::apply_self_policy(s_);

  try {
    dev_ = vi::gpu::Device::create(vi::gpu::DeviceOptions::from_env());
  } catch (const vi::gpu::NoAdapterError& e) {
    throw RefrenderError(kExitError, std::string("no hardware D3D12 adapter: ") + e.what());
  }
  if (enhanced_) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 o12{};
    if (FAILED(dev_->d3d()->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &o12, sizeof o12)) ||
        !o12.EnhancedBarriersSupported)
      throw FeatureUnavailableError("barriers=enhanced: D3D12_OPTIONS12.EnhancedBarriersSupported is FALSE");
  }

  if (headless_) {
    output_ = {opt_.headless_width, opt_.headless_height};
  } else {
    window_.emplace();
    detail::WindowOptions wo;
    wo.width = static_cast<uint32_t>(s_.integer("width"));
    wo.height = static_cast<uint32_t>(s_.integer("height"));
    wo.borderless = s_.text("output_mode") == "borderless";
    wo.activate = opt_.activate_window;
    std::string err;
    if (!window_->create(wo, err)) throw RefrenderError(kExitError, "window: " + err);
    output_ = {window_->client_width(), window_->client_height()};
  }

  upscaler_ = create_selected<IUpscaler>(FeatureKind::Upscaler, s_);
  upscaler_name_ = selected_feature(FeatureKind::Upscaler, s_).name;
  latency_ = create_selected<ILatencyHook>(FeatureKind::LatencyHook, s_);
  latency_name_ = selected_feature(FeatureKind::LatencyHook, s_).name;
  streamer_ = create_selected<IStreamer>(FeatureKind::Streamer, s_);
  streamer_name_ = selected_feature(FeatureKind::Streamer, s_).name;
  if (!headless_) {
    present_ = create_selected<IPresentPath>(FeatureKind::PresentPath, s_);
    present_name_ = selected_feature(FeatureKind::PresentPath, s_).name;
  }
  // An SDK upscaler needs the device to answer input_extent() (XeSS: context first, then the optimal resolution).
  upscaler_live_ = true;
  upscaler_->attach(*this);
  internal_ = upscaler_->input_extent(output_, s_);
  internal_.width = std::clamp<uint32_t>(internal_.width, 1, 16384);
  internal_.height = std::clamp<uint32_t>(internal_.height, 1, 16384);
  jitter_ = upscaler_->wants_jitter();

  create_root_signature();
  create_heaps();
  create_textures();
  create_psos();
  // The latency hook exists before the swap chain: XeSS-FG's proxy swap chain fails to initialise without an XeLL
  // context (xess_fg_developer_guide_english.md, "Connect with XeLL").
  latency_live_ = true;
  latency_->init(*this);
  // A hook that applies frame_cap_hz itself (XeLL: xellSetSleepMode minimumIntervalUs) owns the cap: the XeLL guide
  // requires the application's own limiter to be off then (xell_developer_guide_english.md "Frame Limiter",
  // "Integration Checklist": "FPS Cap is controlled via xellSetSleepMode API when Low Latency mode is active").
  if (latency_->limits_frame_rate()) cap_period_ticks_ = 0;
  if (headless_) create_headless_target();
  else create_swap_chain();
  create_timing();

  upscaler_->init(*this, internal_, output_);
  streamer_live_ = true;
  streamer_->start(*this);

  for (uint32_t i = 0; i < kSlots; ++i) {
    auto c = std::make_unique<vi::gpu::CommandContext>(dev_->d3d(), D3D12_COMMAND_LIST_TYPE_DIRECT, L"refrender.frame");
    c->close();
    ctx_.push_back(std::move(c));
  }

  // Per-frame instances + constants live in a FrameRing on the GPU upload heap (UMA, OPTIONS16
  // GPUUploadHeapSupported). CacheCoherentUMA is FALSE on this machine (config/hardware_profile.json:1032), so these
  // pages are write-combined: the CPU writes them sequentially, once, and never reads them back - the instance
  // array is generated in cached memory and copied in one sequential pass (FrameRing::push).
  uma_ = std::make_unique<vi::gpu::UmaAllocator>(dev_->d3d(), vi::gpu::query_memory_architecture(dev_->d3d()));
  const uint64_t per_frame = (uint64_t{object_count_} * sizeof(Instance) + 255) / 256 * 256 + 4096;
  ring_ = std::make_unique<vi::gpu::FrameRing>(*uma_, per_frame * (kSlots + 1), kSlots, L"refrender.frame_ring");

  SimParams sp;
  sp.seed = seed_;
  sp.object_count = object_count_;
  sp.path_frames = path_frames_;
  sp.cpu_sim_iterations = static_cast<uint32_t>(s_.integer("cpu_sim_iterations"));
  sp.cpu_workers = static_cast<uint32_t>(s_.integer("cpu_workers"));
  sim_ = std::make_unique<Simulator>(sp);
  instances_.resize(object_count_);
  markers_ = std::make_unique<detail::PmMarkers>(s_.text("pm_markers") == "on");
  if (opt_.hash_instances) instance_sha_ = std::make_unique<vi::Sha256>();
  if (headless_) image_chain_ = std::make_unique<vi::Sha256>();
}

void Renderer::create_root_signature() {
  D3D12_ROOT_PARAMETER1 p[3]{};
  p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  p[0].Constants.ShaderRegister = 0;  // b0
  p[0].Constants.RegisterSpace = 0;
  p[0].Constants.Num32BitValues = 16;
  p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
  p[1].Descriptor.ShaderRegister = 1;  // b1
  p[1].Descriptor.RegisterSpace = 0;
  p[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  p[2].Descriptor.ShaderRegister = 0;  // t0
  p[2].Descriptor.RegisterSpace = 0;
  p[2].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  D3D12_STATIC_SAMPLER_DESC smp[2]{};
  for (int i = 0; i < 2; ++i) {
    smp[i].Filter = i == 0 ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_MIN_MAG_MIP_POINT;
    smp[i].AddressU = smp[i].AddressV = smp[i].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    smp[i].MipLODBias = 0;
    smp[i].MaxAnisotropy = 1;
    smp[i].ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    smp[i].BorderColor = D3D12_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
    smp[i].MinLOD = 0;
    smp[i].MaxLOD = D3D12_FLOAT32_MAX;
    smp[i].ShaderRegister = static_cast<UINT>(i);
    smp[i].RegisterSpace = 0;
    smp[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  D3D12_ROOT_SIGNATURE_DESC1 d{};
  d.NumParameters = 3;
  d.pParameters = p;
  d.NumStaticSamplers = 2;
  d.pStaticSamplers = smp;
  // SM 6.6 ResourceDescriptorHeap[] (ResourceBindingTier 3 on the Arc 140V, hardware_profile.json:1051).
  d.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
  rs_ = vi::gpu::create_root_signature(dev_->d3d(), d);
  rs_.rs->SetName(L"refrender.root_signature");
}

void Renderer::create_heaps() {
  ID3D12Device* d = dev_->d3d();
  D3D12_DESCRIPTOR_HEAP_DESC hd{};
  hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  hd.NumDescriptors = kDescriptorCapacity;
  hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  VI_GPU_CHECK(d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv_heap_)));
  hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  hd.NumDescriptors = kRtvCapacity;
  hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
  VI_GPU_CHECK(d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv_heap_)));
  hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
  hd.NumDescriptors = 1;
  VI_GPU_CHECK(d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dsv_heap_)));
  srv_inc_ = d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  rtv_inc_ = d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::alloc_rtv() {
  if (rtv_next_ >= kRtvCapacity) throw GpuError("refrender: RTV heap exhausted", E_OUTOFMEMORY);
  D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += static_cast<SIZE_T>(rtv_next_++) * rtv_inc_;
  return h;
}

Texture Renderer::create_texture(const wchar_t* name, DXGI_FORMAT format, Extent e, D3D12_RESOURCE_FLAGS flags,
                                 const D3D12_CLEAR_VALUE* clear) {
  D3D12_RESOURCE_DESC rd{};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  rd.Width = e.width;
  rd.Height = e.height;
  rd.DepthOrArraySize = 1;
  rd.MipLevels = 1;
  rd.Format = format;
  rd.SampleDesc = {1, 0};
  rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  rd.Flags = flags;
  const D3D12_HEAP_PROPERTIES heap = vi::gpu::heap_properties(D3D12_HEAP_TYPE_DEFAULT);
  Texture t;
  // COMMON: identical in the legacy-state and the enhanced-layout model (LAYOUT_COMMON), so both barrier modes
  // start from the same tracked state.
  VI_GPU_CHECK(dev_->d3d()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON,
                                                    clear, IID_PPV_ARGS(&t.res)));
  t.res->SetName(name);
  t.use = Use::Common;
  return t;
}

void Renderer::create_textures() {
  ID3D12Device* d = dev_->d3d();
  auto srv = [&](Texture& t, DXGI_FORMAT f) {
    const DescriptorSlot s = allocate_descriptors(1);
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = f;
    v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    d->CreateShaderResourceView(t.res.Get(), &v, s.cpu);
    t.srv = s.index;
  };
  auto uav = [&](Texture& t, DXGI_FORMAT f) {
    const DescriptorSlot s = allocate_descriptors(1);
    D3D12_UNORDERED_ACCESS_VIEW_DESC v{};
    v.Format = f;
    v.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    d->CreateUnorderedAccessView(t.res.Get(), nullptr, &v, s.cpu);
    t.uav = s.index;
  };
  D3D12_CLEAR_VALUE cv{};
  cv.Format = kSceneFormat;  // colour clear (0,0,0,0): alpha 0 marks background
  scene_color_ = create_texture(L"refrender.scene_color", kSceneFormat, internal_, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                &cv);
  scene_color_.rtv = alloc_rtv();
  d->CreateRenderTargetView(scene_color_.res.Get(), nullptr, scene_color_.rtv);
  srv(scene_color_, kSceneFormat);

  cv.Format = kMotionFormat;
  motion_ = create_texture(L"refrender.motion", kMotionFormat, internal_, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, &cv);
  motion_.rtv = alloc_rtv();
  d->CreateRenderTargetView(motion_.res.Get(), nullptr, motion_.rtv);
  srv(motion_, kMotionFormat);

  D3D12_CLEAR_VALUE dv{};
  dv.Format = DXGI_FORMAT_D32_FLOAT;
  dv.DepthStencil.Depth = 1.0f;
  depth_ = create_texture(L"refrender.depth", DXGI_FORMAT_R32_TYPELESS, internal_,
                          D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, &dv);
  depth_.dsv = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
  D3D12_DEPTH_STENCIL_VIEW_DESC dsvd{};
  dsvd.Format = DXGI_FORMAT_D32_FLOAT;
  dsvd.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
  d->CreateDepthStencilView(depth_.res.Get(), &dsvd, depth_.dsv);
  srv(depth_, DXGI_FORMAT_R32_FLOAT);

  density_ = create_texture(L"refrender.particle_density", DXGI_FORMAT_R32_UINT, internal_,
                            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, nullptr);
  uav(density_, DXGI_FORMAT_R32_UINT);
  srv(density_, DXGI_FORMAT_R32_UINT);

  upscaled_ = create_texture(L"refrender.upscaled", kSceneFormat, output_, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                             nullptr);
  uav(upscaled_, kSceneFormat);
  srv(upscaled_, kSceneFormat);

  // Frame generation tags a HUD-less colour in the back-buffer format (XeSS-FG requirement): only then is the
  // tonemapped frame also written, without the HUD, into this texture.
  if (present_ && present_->wants_hudless_color()) {
    D3D12_CLEAR_VALUE hv{};
    hv.Format = kOutputFormat;
    hudless_ = create_texture(L"refrender.hudless_color", kOutputFormat, output_,
                              D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, &hv);
    hudless_.rtv = alloc_rtv();
    d->CreateRenderTargetView(hudless_.res.Get(), nullptr, hudless_.rtv);
    srv(hudless_, kOutputFormat);
  }
}

ComPtr<ID3D12PipelineState> Renderer::graphics_pso(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
  if (pso_cache_) return pso_cache_->get_graphics(d, rs_.hash);
  ++direct_pso_creates_;
  return vi::gpu::create_graphics_pso(dev_->d3d(), d);
}

void Renderer::create_psos() {
  const std::string& mode = s_.text("pso_cache");
  pso_info_["mode"] = mode;
  vi::Stopwatch sw;
  if (mode != "off") {
    const std::filesystem::path dir = data_dir() / "pso_cache";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (mode == "cold") {
      const bool removed = std::filesystem::remove(dir / "refrender.vipl", ec);
      pso_info_["cold_deleted_library"] = removed;
    }
    pso_cache_ = std::make_unique<vi::gpu::PsoCache>(dev_->d3d(), vi::gpu::make_pso_cache_identity(*dev_), dir,
                                                     "refrender");
    pso_info_["open_result"] = vi::gpu::PsoCache::to_string(pso_cache_->open_result());
  }
  D3D12_SHADER_BYTECODE ps = detail::ref_shader(detail::RefShader::ScenePS);
  if (mode == "cold") {
    const uint32_t salt = detail::random_salt();
    auto r = detail::compile_scene_ps(salt);
    if (!r) throw FeatureUnavailableError("pso_cache=cold: " + r.error());
    scene_ps_runtime_ = std::move(r->dxil);
    ps = {scene_ps_runtime_.data(), scene_ps_runtime_.size()};
    pso_info_["scene_ps_source"] = "runtime_dxc";
    pso_info_["scene_ps_salt"] = salt;
    pso_info_["scene_ps_compile_ms"] = r->compile_ms;
  } else {
    pso_info_["scene_ps_source"] = "embedded";
  }
  result_.scene_ps_sha256 =
      vi::sha256_hex(std::span<const std::byte>(static_cast<const std::byte*>(ps.pShaderBytecode), ps.BytecodeLength));
  pso_info_["scene_ps_sha256"] = result_.scene_ps_sha256;

  // Scene: two render targets (colour, motion) + D32 depth, no culling (procedural cubes), depth LESS.
  D3D12_GRAPHICS_PIPELINE_STATE_DESC g =
      vi::gpu::solid_pso_desc(rs_, vi::gpu::ShaderId::FullscreenVS, vi::gpu::ShaderId::SolidPS, kSceneFormat);
  g.VS = detail::ref_shader(detail::RefShader::SceneVS);
  g.PS = ps;
  g.NumRenderTargets = 2;
  g.RTVFormats[0] = kSceneFormat;
  g.RTVFormats[1] = kMotionFormat;
  g.DSVFormat = DXGI_FORMAT_D32_FLOAT;
  g.DepthStencilState.DepthEnable = TRUE;
  g.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
  g.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
  pso_scene_ = graphics_pso(g);

  // Output passes: vi_gpu's fullscreen-triangle VS + our pixel shaders, RGBA8 target, no depth.
  D3D12_GRAPHICS_PIPELINE_STATE_DESC t =
      vi::gpu::solid_pso_desc(rs_, vi::gpu::ShaderId::FullscreenVS, vi::gpu::ShaderId::SolidPS, kOutputFormat);
  t.PS = detail::ref_shader(detail::RefShader::TonemapPS);
  pso_tonemap_ = graphics_pso(t);
  t.PS = detail::ref_shader(detail::RefShader::DigitsPS);
  pso_digits_ = graphics_pso(t);

  pso_particles_ = compute_pso(detail::ref_shader(detail::RefShader::ParticlesCS));
  pso_particles_clear_ = compute_pso(detail::ref_shader(detail::RefShader::ParticlesClearCS));
  pso_info_["core_pso_create_ms"] = sw.elapsed_ms();
}

void Renderer::create_swap_chain() {
  SwapChainParams p;
  p.hwnd = window_->hwnd();
  p.width = output_.width;
  p.height = output_.height;
  p.buffer_count = kSwapBuffers;
  p.format = kOutputFormat;
  p.vsync = vsync_;
  p.max_frame_latency = static_cast<uint32_t>(s_.integer("max_frame_latency"));
  present_live_ = true;
  present_->create_swap_chain(*this, p);
  IDXGISwapChain3* sc = present_->swap_chain();
  if (!sc) throw GpuError("present path returned no swap chain", E_FAIL);
  waitable_.reset(sc->GetFrameLatencyWaitableObject());
  DXGI_SWAP_CHAIN_DESC1 sd{};
  VI_GPU_CHECK(sc->GetDesc1(&sd));
  for (UINT i = 0; i < sd.BufferCount; ++i) {
    Texture t;
    VI_GPU_CHECK(sc->GetBuffer(i, IID_PPV_ARGS(&t.res)));
    t.use = Use::Present;
    t.rtv = alloc_rtv();
    D3D12_RENDER_TARGET_VIEW_DESC rv{};
    rv.Format = sd.Format;
    rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    dev_->d3d()->CreateRenderTargetView(t.res.Get(), &rv, t.rtv);
    back_buffers_.push_back(std::move(t));
  }
  Value s = Value::object();
  s["swap_effect"] = "DXGI_SWAP_EFFECT_FLIP_DISCARD";
  s["buffer_count"] = sd.BufferCount;
  s["width"] = sd.Width;
  s["height"] = sd.Height;
  s["format"] = "DXGI_FORMAT_R8G8B8A8_UNORM";
  s["frame_latency_waitable"] = waitable_.valid();
  s["max_frame_latency"] = p.max_frame_latency;
  s["tearing"] = present_->tearing_enabled();
  s["sync_interval"] = vsync_ ? 1 : 0;
  swap_chain_info_ = std::move(s);
}

void Renderer::create_headless_target() {
  D3D12_CLEAR_VALUE cv{};
  cv.Format = kOutputFormat;
  headless_target_ =
      create_texture(L"refrender.headless_target", kOutputFormat, output_, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, &cv);
  headless_target_.rtv = alloc_rtv();
  dev_->d3d()->CreateRenderTargetView(headless_target_.res.Get(), nullptr, headless_target_.rtv);
  const D3D12_RESOURCE_DESC rd = headless_target_.res->GetDesc();
  UINT rows = 0;
  UINT64 row_bytes = 0, total = 0;
  dev_->d3d()->GetCopyableFootprints(&rd, 0, 1, 0, &image_fp_, &rows, &row_bytes, &total);
  // READBACK heap: WRITE_BACK (cached) CPU pages; on this non-coherent UMA every read goes through Map with a read
  // range so the driver can invalidate stale CPU cache lines (harvest()).
  for (uint32_t i = 0; i < kSlots; ++i)
    image_readback_.push_back(vi::gpu::create_buffer(dev_->d3d(), total,
                                                     vi::gpu::heap_properties(D3D12_HEAP_TYPE_READBACK),
                                                     D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE,
                                                     L"refrender.image_readback"));
}

void Renderer::create_timing() {
  D3D12_QUERY_HEAP_DESC qd{};
  qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
  qd.Count = 2 * kSlots;
  VI_GPU_CHECK(dev_->d3d()->CreateQueryHeap(&qd, IID_PPV_ARGS(&query_heap_)));
  ts_readback_ = vi::gpu::create_buffer(dev_->d3d(), 16ull * kSlots, vi::gpu::heap_properties(D3D12_HEAP_TYPE_READBACK),
                                        D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE,
                                        L"refrender.timestamps");
  UINT64 f = 0;
  VI_GPU_CHECK(queue()->GetTimestampFrequency(&f));
  gpu_freq_ = f;
  calibrate(0);
}

void Renderer::calibrate(uint64_t frame) {
  UINT64 g = 0, c = 0;
  const HRESULT hr = queue()->GetClockCalibration(&g, &c);
  Calibration cal;
  cal.frame = frame;
  if (SUCCEEDED(hr)) {
    cal.gpu = g;
    cal.qpc = static_cast<int64_t>(c);
    cal.valid = true;
  } else {
    VI_WARN("refrender: GetClockCalibration failed (%s) at frame %llu", hr_hex(hr).c_str(),
            static_cast<unsigned long long>(frame));
    if (!calibrations_.empty()) {
      cal = calibrations_.back();  // keep mapping with the last good sample
      cal.frame = frame;
    }
  }
  calibrations_.push_back(cal);
}

int64_t Renderer::gpu_to_qpc(uint64_t gpu, const Calibration& c) const {
  const double delta = static_cast<double>(static_cast<int64_t>(gpu - c.gpu));
  return c.qpc + std::llround(delta * static_cast<double>(vi::qpc_frequency()) / static_cast<double>(gpu_freq_));
}

// ---- frame loop --------------------------------------------------------------------------------------------------
void Renderer::loop() {
  const uint64_t warmup = opt_.warmup_frames;
  std::optional<uint64_t> measured;
  if (opt_.bench_frames) measured = opt_.bench_frames;
  else if (opt_.bench_loops) measured = opt_.bench_loops * path_frames_;
  const uint64_t total = measured ? warmup + *measured : UINT64_MAX;
  if (measured) records_.reserve(static_cast<size_t>(std::min<uint64_t>(*measured, 1u << 22)));
  run_start_qpc_ = vi::qpc_now();
  const int64_t max_ticks =
      opt_.max_seconds > 0 ? static_cast<int64_t>(opt_.max_seconds * static_cast<double>(vi::qpc_frequency())) : 0;
  for (uint64_t f = 0; f < total; ++f) {
    if (window_ && !window_->pump()) {
      exit_reason_ = "window_closed";
      break;
    }
    if (max_ticks && vi::qpc_now() - run_start_qpc_ >= max_ticks) {
      exit_reason_ = "timeout";
      break;
    }
    if (f == warmup) measured_start_qpc_ = vi::qpc_now();
    frame(f);
    ++frames_rendered_;
  }
  measured_end_qpc_ = vi::qpc_now();
  if (!measured || headless_ || exit_reason_ != "completed" || frames_rendered_ != total) return;
  // Post-roll (RunOptions::post_roll_frames): the measured frames are done; these follow with the next frame ids
  // and every marker but are not recorded, so an external capture's tail (vi/capture/capture.h stop()) falls on them.
  // A closed window or the safety timeout only ends the post-roll: the measured run is complete.
  measured_end_frame_ = total;
  for (uint64_t f = total; f < total + opt_.post_roll_frames; ++f) {
    if (window_ && !window_->pump()) break;
    if (max_ticks && vi::qpc_now() - run_start_qpc_ >= max_ticks) break;
    frame(f);
    ++post_roll_rendered_;
  }
}

// The DXGI flip model numbers presents: GetLastPresentCount is the present ID of the last Present, and
// DXGI_FRAME_STATISTICS.PresentCount the ID of the last image presented to the monitor (Microsoft Learn, "DXGI flip
// model", Frame synchronization). Releasing the swap chain earlier can discard the final present, and then the
// capture also loses the frame before it (vi/capture/capture.h stop()). Bounded (an occluded or minimised window
// never displays): 500 ms. DwmFlush between polls because statistics may need it to update on hardware flip queue
// systems (IDXGISwapChain::GetFrameStatistics remarks). Teardown only: nothing here is measured.
void Renderer::await_final_present() {
  if (!present_ || headless_) return;
  IDXGISwapChain3* sc = present_->swap_chain();
  if (!sc) return;
  final_present_ = Value::object();
  UINT last = 0;
  if (FAILED(sc->GetLastPresentCount(&last))) {
    final_present_["displayed"] = nullptr;
    return;
  }
  const int64_t t0 = vi::qpc_now();
  const int64_t deadline = t0 + vi::qpc_frequency() / 2;
  bool displayed = false;
  HRESULT hr = S_OK;
  for (;;) {
    DXGI_FRAME_STATISTICS fs{};
    hr = sc->GetFrameStatistics(&fs);
    // Modular: present IDs are a running UINT count.
    if (SUCCEEDED(hr) && static_cast<int32_t>(fs.PresentCount - last) >= 0) {
      displayed = true;
      break;
    }
    if (vi::qpc_now() >= deadline) break;
    if (FAILED(DwmFlush())) Sleep(1);
  }
  final_present_["displayed"] = displayed;
  final_present_["last_present_count"] = static_cast<uint64_t>(last);
  final_present_["wait_ms"] = vi::qpc_to_ms(vi::qpc_now() - t0);
  if (!displayed && FAILED(hr)) final_present_["stats_hr"] = hr_hex(hr);
}

void Renderer::bind_common(ID3D12GraphicsCommandList* cl, D3D12_GPU_VIRTUAL_ADDRESS frame_cb,
                           D3D12_GPU_VIRTUAL_ADDRESS instances) {
  // The heap must be bound before a root signature with CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED.
  ID3D12DescriptorHeap* heaps[] = {srv_heap_.Get()};
  cl->SetDescriptorHeaps(1, heaps);
  cl->SetComputeRootSignature(rs_.get());
  cl->SetGraphicsRootSignature(rs_.get());
  cl->SetComputeRootConstantBufferView(1, frame_cb);
  cl->SetGraphicsRootConstantBufferView(1, frame_cb);
  cl->SetComputeRootShaderResourceView(2, instances);
  cl->SetGraphicsRootShaderResourceView(2, instances);
}

HudBox Renderer::hud_box(uint32_t frame_id) const {
  HudBox b;
  DigitsConstants& c = b.c;
  c.value = frame_id;
  c.num_digits = decimal_digits(frame_id);
  c.cell_h = std::max<uint32_t>(7, output_.height / 40);
  c.cell_w = std::max<uint32_t>(4, c.cell_h * 3 / 5);
  c.gap = std::max<uint32_t>(2, c.cell_h / 4);
  c.origin_x = 8;
  c.origin_y = 8;
  for (int i = 0; i < 4; ++i) {
    c.fg[i] = 1.0f;
    c.bg[i] = i == 3 ? 1.0f : 0.0f;
  }
  b.x = c.origin_x;
  b.y = c.origin_y;
  b.w = c.gap + c.num_digits * (c.cell_w + c.gap);
  b.h = c.cell_h + 2 * c.gap;
  // Clip to the output, keeping the far corners untouched.
  if (b.x >= output_.width || b.y >= output_.height) {
    b.w = b.h = 0;
  } else {
    b.w = std::min(b.w, output_.width - b.x);
    b.h = std::min(b.h, output_.height - b.y);
  }
  return b;
}

void Renderer::record(uint32_t slot, uint64_t f, D3D12_GPU_VIRTUAL_ADDRESS instances,
                      D3D12_GPU_VIRTUAL_ADDRESS frame_cb) {
  vi::gpu::CommandContext& ctx = *ctx_[slot];
  ctx.reset();
  ID3D12GraphicsCommandList* cl = ctx.list();
  detail::Barriers b(cl, enhanced_);
  cl->EndQuery(query_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * slot);
  bind_common(cl, frame_cb, instances);

  // Particles: clear the density texture, then splat.
  b.transition(density_.res.Get(), density_.use, Use::UnorderedAccess);
  b.flush();
  ParticleConstants pc{};
  pc.count = particle_count_;
  pc.seed = seed_;
  pc.density_uav = density_.uav;
  pc.width = internal_.width;
  pc.height = internal_.height;
  cl->SetPipelineState(pso_particles_clear_.Get());
  cl->SetComputeRoot32BitConstants(0, 16, &pc, 0);
  cl->Dispatch((internal_.width + 7) / 8, (internal_.height + 7) / 8, 1);
  if (particle_count_ > 0) {
    b.uav(density_.res.Get());
    b.flush();
    cl->SetPipelineState(pso_particles_.Get());
    cl->Dispatch((particle_count_ + 255) / 256, 1, 1);
  }
  b.transition(density_.res.Get(), density_.use, Use::ShaderResource);

  // Scene.
  b.transition(scene_color_.res.Get(), scene_color_.use, Use::RenderTarget);
  b.transition(motion_.res.Get(), motion_.use, Use::RenderTarget);
  b.transition(depth_.res.Get(), depth_.use, Use::DepthWrite);
  b.flush();
  const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = {scene_color_.rtv, motion_.rtv};
  cl->OMSetRenderTargets(2, rtvs, FALSE, &depth_.dsv);
  const float zero[4] = {0, 0, 0, 0};
  cl->ClearRenderTargetView(scene_color_.rtv, zero, 0, nullptr);
  cl->ClearRenderTargetView(motion_.rtv, zero, 0, nullptr);
  cl->ClearDepthStencilView(depth_.dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
  D3D12_VIEWPORT vp{0, 0, static_cast<float>(internal_.width), static_cast<float>(internal_.height), 0, 1};
  D3D12_RECT sr{0, 0, static_cast<LONG>(internal_.width), static_cast<LONG>(internal_.height)};
  cl->RSSetViewports(1, &vp);
  cl->RSSetScissorRects(1, &sr);
  cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  cl->SetPipelineState(pso_scene_.Get());
  SceneConstants sc{};
  sc.shading_iterations = shading_iterations_;
  sc.salt_probe = kSaltProbe;
  sc.object_count = object_count_;
  cl->SetGraphicsRoot32BitConstants(0, 16, &sc, 0);
  cl->DrawInstanced(36, object_count_, 0, 0);
  b.transition(scene_color_.res.Get(), scene_color_.use, Use::ShaderResource);
  b.transition(motion_.res.Get(), motion_.use, Use::ShaderResource);
  b.transition(depth_.res.Get(), depth_.use, Use::ShaderResource);
  b.transition(upscaled_.res.Get(), upscaled_.use, Use::UnorderedAccess);
  b.flush();

  // Upscale (feature seam).
  UpscaleInputs in;
  in.cl = cl;
  in.color = scene_color_.res.Get();
  in.depth = depth_.res.Get();
  in.motion = motion_.res.Get();
  in.output = upscaled_.res.Get();
  in.color_srv = scene_color_.srv;
  in.depth_srv = depth_.srv;
  in.motion_srv = motion_.srv;
  in.output_uav = upscaled_.uav;
  in.input = internal_;
  in.output_extent = output_;
  if (jitter_) halton_jitter(f, in.jitter_x, in.jitter_y);
  in.reset = f == 0;
  in.frame_id = static_cast<uint32_t>(f);
  upscaler_->record(in);
  bind_common(cl, frame_cb, instances);
  b.transition(upscaled_.res.Get(), upscaled_.use, Use::ShaderResource);

  // Output: tonemap + HUD into the back buffer (or the headless target).
  TonemapConstants tc{};
  tc.color_srv = upscaled_.srv;
  tc.density_srv = density_.srv;
  tc.out_width = output_.width;
  tc.out_height = output_.height;
  tc.in_width = internal_.width;
  tc.in_height = internal_.height;
  for (int i = 0; i < 3; ++i) tc.background[i] = static_cast<float>(kBackground[i]) / 255.0f;
  tc.background[3] = 1.0f;
  tc.glow[0] = 1.0f;
  tc.glow[1] = 0.75f;
  tc.glow[2] = 0.35f;
  tc.glow[3] = 0.0f;
  cl->SetPipelineState(pso_tonemap_.Get());
  cl->SetGraphicsRoot32BitConstants(0, 16, &tc, 0);
  vp = {0, 0, static_cast<float>(output_.width), static_cast<float>(output_.height), 0, 1};
  sr = {0, 0, static_cast<LONG>(output_.width), static_cast<LONG>(output_.height)};
  cl->RSSetViewports(1, &vp);
  cl->RSSetScissorRects(1, &sr);
  if (hudless_.res) {
    // HUD-less copy for a frame-generation present path: same tonemap, no HUD; left in the shader-resource state
    // PresentFrame::resource_state documents.
    b.transition(hudless_.res.Get(), hudless_.use, Use::RenderTarget);
    b.flush();
    cl->OMSetRenderTargets(1, &hudless_.rtv, FALSE, nullptr);
    cl->DrawInstanced(3, 1, 0, 0);
    b.transition(hudless_.res.Get(), hudless_.use, Use::ShaderResource);
  }
  Texture& target = headless_ ? headless_target_ : back_buffers_[present_->swap_chain()->GetCurrentBackBufferIndex()];
  b.transition(target.res.Get(), target.use, Use::RenderTarget);
  b.flush();
  cl->OMSetRenderTargets(1, &target.rtv, FALSE, nullptr);
  cl->DrawInstanced(3, 1, 0, 0);
  const HudBox hud = hud_box(static_cast<uint32_t>(f));
  if (hud.w && hud.h) {
    const D3D12_RECT hud_rect{static_cast<LONG>(hud.x), static_cast<LONG>(hud.y), static_cast<LONG>(hud.x + hud.w),
                              static_cast<LONG>(hud.y + hud.h)};
    cl->RSSetScissorRects(1, &hud_rect);
    cl->SetPipelineState(pso_digits_.Get());
    cl->SetGraphicsRoot32BitConstants(0, 16, &hud.c, 0);
    cl->DrawInstanced(3, 1, 0, 0);
  }
  b.transition(target.res.Get(), target.use, headless_ ? Use::CopySource : Use::Present);
  b.flush();
  if (headless_) {
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = image_readback_[slot].Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = image_fp_;
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = target.res.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  }
  cl->EndQuery(query_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * slot + 1);
  cl->ResolveQueryData(query_heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2 * slot, 2, ts_readback_.Get(), 16ull * slot);
}

void Renderer::frame(uint64_t f) {
  const uint32_t id = static_cast<uint32_t>(f);
  const bool measured = f >= opt_.warmup_frames && f < measured_end_frame_;
  FrameRecord rec;
  rec.frame_id = id;

  if (waitable_.valid() && !frame_slot_held_) {
    if (WaitForSingleObjectEx(waitable_.get(), 1000, TRUE) == WAIT_TIMEOUT) ++waitable_timeouts_;
  }
  frame_slot_held_ = true;
  if (cap_period_ticks_ > 0) {
    // Fixed-cadence deadline; precise_sleep_until_qpc with no spin tail: CPU and GPU share one power budget, so the
    // cap never busy-waits.
    const int64_t now = vi::qpc_now();
    if (next_deadline_ == 0) {
      next_deadline_ = now;
    } else {
      next_deadline_ += cap_period_ticks_;
      if (next_deadline_ < now - cap_period_ticks_) next_deadline_ = now;  // fell behind: resynchronise
      vi::runtime::precise_sleep_until_qpc(next_deadline_, 0);
    }
  }
  latency_->sleep(id);
  rec.qpc_frame_start = vi::qpc_now();
  streamer_->frame(id);

  markers_->app(LatencyMarker::SimulationStart, id);
  latency_->marker(LatencyMarker::SimulationStart, id);
  rec.qpc_sim_begin = vi::qpc_now();
  last_chain_ = sim_->step(f, instances_);
  rec.qpc_sim_end = vi::qpc_now();
  markers_->app(LatencyMarker::SimulationEnd, id);
  latency_->marker(LatencyMarker::SimulationEnd, id);
  const std::span<const std::byte> inst_bytes = std::as_bytes(std::span<const Instance>(instances_));
  if (instance_sha_ && measured) instance_sha_->update(inst_bytes);

  const uint32_t slot = static_cast<uint32_t>(f % kSlots);
  if (slot_frame_[slot] >= 0) {
    dev_->queue().wait(slot_fence_[slot]);
    harvest(slot);
  }
  ring_->begin_frame(dev_->queue());
  const auto inst = ring_->push(inst_bytes, 256);
  if (f > 0 && f % kCalibrationInterval == 0) calibrate(f);
  slot_calib_[slot] = calibrations_.size() - 1;

  FrameConstants fc{};
  float jx = 0, jy = 0;
  if (jitter_) halton_jitter(f, jx, jy);
  const Camera cam = camera_for_frame(f, path_frames_, internal_.width, internal_.height, jx, jy);
  const Camera prev = camera_for_frame(f == 0 ? path_frames_ - 1 : f - 1, path_frames_, internal_.width,
                                       internal_.height, 0, 0);
  copy_mat(cam.view_proj, fc.view_proj);
  copy_mat(cam.view_proj_nojit, fc.view_proj_nojit);
  copy_mat(prev.view_proj_nojit, fc.prev_view_proj);
  for (int i = 0; i < 3; ++i) fc.camera_pos[i] = cam.eye[i];
  const float l[3] = {-0.4f, -1.0f, -0.3f};
  const float ll = std::sqrt(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
  for (int i = 0; i < 3; ++i) fc.light_dir[i] = l[i] / ll;
  fc.params[0] = static_cast<float>(path_t(f, path_frames_));
  fc.params[1] = static_cast<float>(f);
  fc.params[2] = static_cast<float>(internal_.width);
  fc.params[3] = static_cast<float>(internal_.height);
  fc.jitter[0] = jx;
  fc.jitter[1] = jy;
  const auto cb = ring_->push(std::as_bytes(std::span<const FrameConstants>(&fc, 1)));
  if (!inst || !cb) throw GpuError("refrender: frame ring exhausted", E_OUTOFMEMORY);

  markers_->app(LatencyMarker::RenderSubmitStart, id);
  latency_->marker(LatencyMarker::RenderSubmitStart, id);
  rec.qpc_submit_begin = vi::qpc_now();
  record(slot, f, inst->gpu, cb->gpu);
  const uint64_t fence = dev_->queue().execute(*ctx_[slot]);
  rec.qpc_submit_end = vi::qpc_now();
  markers_->app(LatencyMarker::RenderSubmitEnd, id);
  latency_->marker(LatencyMarker::RenderSubmitEnd, id);

  if (present_) {
    markers_->app(LatencyMarker::PresentStart, id);
    latency_->marker(LatencyMarker::PresentStart, id);
    PresentFrame pf;
    pf.frame_id = id;
    pf.vsync = vsync_;
    pf.hudless_color = hudless_.res.Get();  // nullptr unless the path asked for it
    pf.depth = depth_.res.Get();
    pf.motion = motion_.res.Get();
    pf.input = internal_;
    pf.output = output_;
    copy_mat(cam.view, pf.view);
    copy_mat(cam.projection, pf.projection);
    pf.jitter_x = jx;
    pf.jitter_y = jy;
    pf.reset = f == 0;
    markers_->present_frame_type_original(id);  // same thread, right before Present (PresentMonProvider.h:50-52)
    rec.qpc_present_begin = vi::qpc_now();
    const PresentOutcome po = present_->present(pf);
    rec.qpc_present_end = vi::qpc_now();
    markers_->app(LatencyMarker::PresentEnd, id);
    latency_->marker(LatencyMarker::PresentEnd, id);
    rec.present_hr = static_cast<int32_t>(po.hr);
    rec.fg_frames_presented = po.frames_presented;
    if (SUCCEEDED(po.hr)) frame_slot_held_ = false;  // DXGI_STATUS_OCCLUDED is a success code too
    if (po.hr == DXGI_STATUS_OCCLUDED) ++occluded_presents_;
    if (FAILED(po.hr)) throw GpuError("Present failed: " + hr_hex(po.hr), po.hr);
    IDXGISwapChain3* sc = present_->swap_chain();
    DXGI_FRAME_STATISTICS fs{};
    const HRESULT shr = sc->GetFrameStatistics(&fs);
    rec.dxgi_stats_hr = static_cast<int32_t>(shr);
    if (SUCCEEDED(shr)) {
      rec.dxgi_present_count = fs.PresentCount;
      rec.dxgi_present_refresh_count = fs.PresentRefreshCount;
      rec.dxgi_sync_refresh_count = fs.SyncRefreshCount;
      rec.dxgi_sync_qpc = fs.SyncQPCTime.QuadPart;
    } else {
      ++stats_failures_;
      last_stats_hr_ = shr;  // e.g. DXGI_ERROR_FRAME_STATISTICS_DISJOINT (seen in the hardware profile)
    }
    UINT lpc = 0;
    if (SUCCEEDED(sc->GetLastPresentCount(&lpc))) rec.last_present_count = lpc;
  } else {
    // Headless: no swap chain, so the frame is handed off where a windowed run presents. The latency hook still gets
    // PRESENT_START/END there: the XeLL guide requires all six markers every frame ("Markers": "All marker types
    // enumerated below must be delivered each frame for XeLL to correctly calculate and execute the xellSleep API
    // call"). Only its render-queue reduction applies (VSync alignment needs a DXGI flip-model Present, guide
    // "Behavior"/"Requirements"). The Intel-PresentMon provider gets no present markers: there is no present.
    latency_->marker(LatencyMarker::PresentStart, id);
    rec.qpc_present_begin = rec.qpc_present_end = vi::qpc_now();
    latency_->marker(LatencyMarker::PresentEnd, id);
    rec.fg_frames_presented = 0;
  }
  slot_fence_[slot] = fence;
  slot_frame_[slot] = static_cast<int64_t>(f);
  ring_->end_frame(fence);
  rec.upscaler = upscaler_name_;
  rec.pso_misses = pso_misses_total();
  if (measured) {
    records_.push_back(std::move(rec));
    latency_->poll(FrameRecordView{std::span<FrameRecord>(records_), static_cast<uint32_t>(opt_.warmup_frames)});
  }
}

void Renderer::harvest(uint32_t slot) {
  const int64_t g = slot_frame_[slot];
  if (g < 0) return;
  slot_frame_[slot] = -1;
  if (static_cast<uint64_t>(g) < opt_.warmup_frames) return;
  const size_t idx = static_cast<size_t>(static_cast<uint64_t>(g) - opt_.warmup_frames);
  if (idx >= records_.size()) return;
  FrameRecord& rec = records_[idx];

  // Timestamps (READBACK heap: Map with the read range so the driver can invalidate the CPU cache on this
  // non-coherent UMA; never kept mapped across GPU writes).
  D3D12_RANGE rr{16ull * slot, 16ull * slot + 16};
  void* p = nullptr;
  if (SUCCEEDED(ts_readback_->Map(0, &rr, &p))) {
    uint64_t ts[2];
    std::memcpy(ts, static_cast<const uint8_t*>(p) + 16ull * slot, sizeof ts);
    const D3D12_RANGE none{0, 0};
    ts_readback_->Unmap(0, &none);
    const Calibration& cal = calibrations_[slot_calib_[slot]];
    if (cal.valid && gpu_freq_) {
      rec.gpu_begin_qpc = gpu_to_qpc(ts[0], cal);
      rec.gpu_end_qpc = gpu_to_qpc(ts[1], cal);
    }
  }
  if (headless_) {
    ID3D12Resource* rb = image_readback_[slot].Get();
    const size_t row = static_cast<size_t>(output_.width) * 4;
    // The last row is not padded to RowPitch (GetCopyableFootprints' total size ends at its last byte).
    const UINT64 size = static_cast<UINT64>(image_fp_.Footprint.RowPitch) * (output_.height - 1) + row;
    D3D12_RANGE ir{static_cast<SIZE_T>(image_fp_.Offset), static_cast<SIZE_T>(image_fp_.Offset + size)};
    void* ip = nullptr;
    VI_GPU_CHECK(rb->Map(0, &ir, &ip));
    const uint8_t* base = static_cast<const uint8_t*>(ip) + image_fp_.Offset;
    last_image_.resize(row * output_.height);
    for (uint32_t y = 0; y < output_.height; ++y)
      std::memcpy(last_image_.data() + row * y, base + static_cast<size_t>(image_fp_.Footprint.RowPitch) * y, row);
    const D3D12_RANGE none{0, 0};
    rb->Unmap(0, &none);
    const std::span<const std::byte> img = std::as_bytes(std::span<const uint8_t>(last_image_));
    image_chain_->update(img);
    last_image_sha_ = vi::sha256_hex(img);
  }
}

void Renderer::drain() {
  dev_->queue().flush();
  // Remaining slots in frame order (the image chain hash depends on it).
  std::array<uint32_t, kSlots> order{};
  for (uint32_t i = 0; i < kSlots; ++i) order[i] = i;
  std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return slot_frame_[a] < slot_frame_[b]; });
  for (uint32_t s : order) harvest(s);
  if (latency_)
    latency_->poll(FrameRecordView{std::span<FrameRecord>(records_), static_cast<uint32_t>(opt_.warmup_frames)});
}

void Renderer::wait_idle_noexcept() {
  if (!dev_) return;
  try {
    dev_->queue().flush();
  } catch (...) {
  }
}

void Renderer::fail(int code, const std::string& reason, const std::string& msg) {
  result_.exit_code = code;
  exit_reason_ = reason;
  result_.error = msg;
  VI_ERROR("refrender: %s", msg.c_str());
}

void Renderer::fail_checking_removal(int code, const std::string& msg) {
  const HRESULT removed = dev_ ? dev_->removed_reason() : S_OK;
  if (FAILED(removed)) {
    fail(kExitDeviceRemoved, "device_removed", msg + " (GetDeviceRemovedReason: " + vi::gpu::hr_string(removed) + ")");
  } else {
    fail(code, "error", msg);
  }
}

// ---- summary -----------------------------------------------------------------------------------------------------
Value Renderer::build_summary() {
  Value s = Value::object();
  for (const std::string& k : summary_keys()) s[k] = nullptr;  // fixed key order; every key always present
  const int64_t qf = vi::qpc_frequency();
  s["schema_version"] = 1;
  s["tool"] = "refrender";
  s["mode"] = headless_ ? "headless" : "windowed";
  s["exit_code"] = result_.exit_code;
  s["exit_reason"] = exit_reason_;
  s["error"] = result_.error;
  s["settings"] = s_.to_json();
  s["settings_sha256"] = s_.effective_sha256();
  {
    Value f = Value::object();
    f["file_name"] = vi::to_utf8(opt_.settings_path.filename().wstring());
    f["sha256"] = opt_.settings_file_sha256.empty() ? Value(nullptr) : Value(opt_.settings_file_sha256);
    s["settings_file"] = std::move(f);
  }
  s["qpc_frequency"] = qf;
  if (dev_) {
    s["adapter"] = dev_->adapter_info().to_json();
    s["umd_version"] = dev_->adapter_info().umd_version;
    s["runtime"] = dev_->runtime().to_json();
    const vi::gpu::RuntimeInfo& rt = dev_->runtime();
    Value v = Value::object();
    v["requested"] = rt.debug_layer_requested;
    v["available"] = rt.debug_layer;
    v["gbv"] = rt.gpu_based_validation;
    v["error"] = rt.debug_layer_error;
    v["errors"] = dev_->validation_error_count();
    v["warnings"] = dev_->validation_warning_count();
    v["barriers"] = s_.text("barriers");
    v["barrier_correctness"] = rt.debug_layer && rt.info_queue_callback
                                   ? "checked by the D3D12 debug layer"
                                   : "UNVERIFIED: D3D12 debug layer not active (Graphics Tools / OA-5)";
    s["validation_layer"] = std::move(v);
  }
  s["output_extent"] = extent_json(output_);
  s["internal_extent"] = extent_json(internal_);
  if (window_) s["display"] = window_->describe();
  if (present_) {
    Value p = Value::object();
    p["path"] = present_name_;
    p["swap_chain"] = swap_chain_info_.clone();
    p["waitable_timeouts"] = waitable_timeouts_;
    p["occluded_presents"] = occluded_presents_;
    p["dxgi_stats_failures"] = stats_failures_;
    if (stats_failures_) p["dxgi_stats_last_failure"] = hr_hex(last_stats_hr_);
    p["refresh_period_source"] = "display mode (EnumDisplaySettingsW) and DXGI frame statistics; never DWM timing";
    p["final_present"] = final_present_.clone();
    s["present"] = std::move(p);
  }
  {
    Value f = Value::object();
    auto feat = [](const std::string& name, const IFeature* impl) {
      Value v = Value::object();
      v["name"] = name;
      v["state"] = impl ? impl->describe() : Value(nullptr);
      return v;
    };
    f["upscaler"] = feat(upscaler_name_, upscaler_.get());
    f["present_path"] = feat(present_name_, present_.get());
    f["latency_hook"] = feat(latency_name_, latency_.get());
    f["streamer"] = feat(streamer_name_, streamer_.get());
    s["features"] = std::move(f);
  }
  {
    Value f = Value::object();
    f["warmup"] = opt_.warmup_frames;
    f["measured"] = static_cast<uint64_t>(records_.size());
    f["rendered"] = frames_rendered_;
    f["post_roll"] = post_roll_rendered_;
    if (opt_.bench_frames) f["requested"] = opt_.bench_frames;
    else if (opt_.bench_loops) f["requested"] = opt_.bench_loops * path_frames_;
    else f["requested"] = nullptr;
    f["bench_loops"] = opt_.bench_loops;
    f["path_frames"] = path_frames_;
    f["loops_covered"] = static_cast<double>(records_.size()) / std::max<uint32_t>(path_frames_, 1);
    f["first_measured_frame_id"] = opt_.warmup_frames;
    s["frames"] = std::move(f);
  }
  s["elapsed_s"] = measured_start_qpc_ && measured_end_qpc_ > measured_start_qpc_
                       ? static_cast<double>(measured_end_qpc_ - measured_start_qpc_) / static_cast<double>(qf)
                       : 0.0;
  std::vector<double> cadence, gpu, sim, pres, display;
  for (size_t i = 0; i < records_.size(); ++i) {
    const FrameRecord& r = records_[i];
    if (i > 0) cadence.push_back(vi::qpc_to_ms(r.qpc_frame_start - records_[i - 1].qpc_frame_start));
    if (r.gpu_begin_qpc && r.gpu_end_qpc) gpu.push_back(vi::qpc_to_ms(*r.gpu_end_qpc - *r.gpu_begin_qpc));
    sim.push_back(vi::qpc_to_ms(r.qpc_sim_end - r.qpc_sim_begin));
    if (r.present_hr) pres.push_back(vi::qpc_to_ms(r.qpc_present_end - r.qpc_present_begin));
  }
  s["app_cadence_ms"] = stats_json(cadence);
  s["gpu_time_ms"] = stats_json(gpu);
  s["sim_time_ms"] = stats_json(sim);
  s["present_call_ms"] = stats_json(pres);
  if (present_) {
    // Display intervals from DXGI_FRAME_STATISTICS (vsync only: at sync interval 0 SyncQPCTime is a vblank time
    // shared by many presents). Only monotonic pairs with exactly one new present are intervals; a vblank passing
    // without a new frame is counted as a repeated-vblank gap.
    Value d = Value::object();
    uint64_t repeated = 0, samples = 0;
    const FrameRecord* prev = nullptr;
    for (const FrameRecord& r : records_) {
      if (!r.dxgi_present_count || !r.dxgi_present_refresh_count || !r.dxgi_sync_qpc) continue;
      ++samples;
      if (prev && *r.dxgi_present_count == *prev->dxgi_present_count) continue;
      if (prev && *r.dxgi_present_count > *prev->dxgi_present_count &&
          *r.dxgi_present_refresh_count >= *prev->dxgi_present_refresh_count) {
        const uint32_t dp = *r.dxgi_present_count - *prev->dxgi_present_count;
        const uint32_t dr = *r.dxgi_present_refresh_count - *prev->dxgi_present_refresh_count;
        if (dr > dp) ++repeated;
        if (dp == 1 && *r.dxgi_sync_qpc > *prev->dxgi_sync_qpc)
          display.push_back(vi::qpc_to_ms(*r.dxgi_sync_qpc - *prev->dxgi_sync_qpc));
      }
      prev = &r;
    }
    d["samples"] = samples;
    d["gaps_with_repeated_vblank"] = repeated;
    d["interval_ms"] = vsync_ ? stats_json(display) : Value(nullptr);
    s["display_interval"] = std::move(d);
  }
  {
    Value p = pso_info_.clone();
    if (pso_cache_) {
      p["hits"] = pso_cache_->hits();
      p["misses"] = pso_cache_->misses();
      p["stores"] = pso_cache_->stores();
    } else {
      p["direct_creates"] = direct_pso_creates_;
    }
    s["pso"] = std::move(p);
  }
  if (!self_policy_.is_null()) {
    Value sp = self_policy_.clone();
    sp["achieved_after_run"] = detail::read_process_policy();
    s["self_policy"] = std::move(sp);
  }
  {
    Value c = Value::object();
    c["qpc_frequency"] = qf;
    c["gpu_timestamp_frequency"] = gpu_freq_;
    c["calibration_interval_frames"] = kCalibrationInterval;
    Value cal = Value::array();
    for (const Calibration& k : calibrations_) {
      Value e = Value::object();
      e["frame"] = k.frame;
      e["gpu_ticks"] = k.gpu;
      e["qpc"] = k.qpc;
      e["valid"] = k.valid;
      cal.push(std::move(e));
    }
    c["calibrations"] = std::move(cal);
    s["clock"] = std::move(c);
  }
  if (markers_) s["markers"] = markers_->describe();
  else s["markers"] = Value::object();
  {
    Value m = Value::object();
    m["object_count"] = object_count_;
    m["cpu_workers"] = s_.integer("cpu_workers");
    m["cpu_sim_iterations"] = s_.integer("cpu_sim_iterations");
    char hex[24];
    std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(last_chain_));
    m["last_chain"] = hex;
    m["instance_sha256"] = result_.instance_sha256.empty() ? Value(nullptr) : Value(result_.instance_sha256);
    s["sim"] = std::move(m);
  }
  if (headless_) {
    Value h = Value::object();
    h["width"] = output_.width;
    h["height"] = output_.height;
    h["image_sha256"] = result_.image_sha256;
    h["last_image_sha256"] = result_.last_image_sha256;
    s["headless"] = std::move(h);
  }
  redact_paths(s, vi::to_utf8(exe_dir().wstring()), env_utf8(L"USERPROFILE"));
  return s;
}

void Renderer::write_outputs() {
  if (!opt_.out_dir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(opt_.out_dir, ec);
    vi::json::DumpOptions dopt;
    dopt.indent = 2;
    dopt.round_trip_doubles = true;
    if (auto w = vi::fs::atomic_write(opt_.out_dir / "frames_inproc.csv", frames_to_csv(records_)); !w)
      VI_ERROR("refrender: writing frames_inproc.csv failed: %s", w.error().message.c_str());
    if (auto w = vi::fs::atomic_write(opt_.out_dir / "summary.json", result_.summary.dump(dopt) + "\n"); !w)
      VI_ERROR("refrender: writing summary.json failed: %s", w.error().message.c_str());
  }
  if (headless_ && !opt_.headless_out.empty() && !last_image_.empty()) {
    std::string ppm = "P6\n" + std::to_string(output_.width) + " " + std::to_string(output_.height) + "\n255\n";
    ppm.reserve(ppm.size() + last_image_.size() / 4 * 3);
    for (size_t i = 0; i + 3 < last_image_.size(); i += 4) ppm.append(reinterpret_cast<const char*>(&last_image_[i]), 3);
    if (auto w = vi::fs::atomic_write(opt_.headless_out, ppm); !w)
      VI_ERROR("refrender: writing the headless image failed: %s", w.error().message.c_str());
  }
}

RunResult Renderer::run() {
  try {
    setup();
    loop();
    drain();
    await_final_present();
    if (pso_cache_) pso_cache_->save();
  } catch (const RefrenderError& e) {
    fail_checking_removal(e.exit_code(), e.what());
  } catch (const GpuError& e) {
    const HRESULT removed = dev_ ? dev_->removed_reason() : S_OK;
    if (FAILED(removed) || e.hr() == DXGI_ERROR_DEVICE_REMOVED || e.hr() == DXGI_ERROR_DEVICE_RESET) {
      fail(kExitDeviceRemoved, "device_removed",
           std::string(e.what()) + " (GetDeviceRemovedReason: " + vi::gpu::hr_string(removed) + ")");
    } else {
      fail(kExitError, "error", e.what());
    }
  } catch (const std::exception& e) {
    // Feature code may surface a removed device as any exception type: still exit 3.
    fail_checking_removal(kExitError, e.what());
  }
  wait_idle_noexcept();
  // Teardown in dependency order. The core first drops its own swap-chain references (back buffers, waitable
  // object) so the present path can really destroy its swap chain; the present path goes before the latency hook
  // (XeLL must be destroyed after XeSS-FG, xess_fg_developer_guide_english.md "Connect with XeLL").
  back_buffers_.clear();
  waitable_.reset();
  // run() never throws: a feature failing during teardown is logged, the summary is still written.
  auto quietly = [](const char* what, auto&& fn) {
    try {
      fn();
    } catch (const std::exception& e) {
      VI_WARN("refrender: %s threw: %s", what, e.what());
    } catch (...) {
      VI_WARN("refrender: %s threw", what);
    }
  };
  if (streamer_live_) quietly("IStreamer::stop", [&] { streamer_->stop(); });
  if (present_live_) quietly("IPresentPath::shutdown", [&] { present_->shutdown(); });
  if (upscaler_live_) quietly("IUpscaler::shutdown", [&] { upscaler_->shutdown(); });
  if (latency_live_) quietly("ILatencyHook::shutdown", [&] { latency_->shutdown(); });

  if (instance_sha_) result_.instance_sha256 = instance_sha_->finish_hex();
  if (image_chain_) result_.image_sha256 = image_chain_->finish_hex();
  result_.last_image_sha256 = last_image_sha_;
  result_.image_width = headless_ ? output_.width : 0;
  result_.image_height = headless_ ? output_.height : 0;
  result_.exit_reason = exit_reason_;
  result_.frames_rendered = frames_rendered_;
  result_.post_roll_rendered = post_roll_rendered_;
  if (dev_) {
    result_.debug_layer_active = dev_->runtime().debug_layer && dev_->runtime().info_queue_callback;
    result_.validation_errors = dev_->validation_error_count();
  }
  result_.summary = build_summary();
  write_outputs();
  if (opt_.keep_last_image) result_.last_image = last_image_;
  if (opt_.keep_records) result_.records = records_;
  return std::move(result_);
}

}  // namespace

const std::vector<std::string>& summary_keys() {
  static const std::vector<std::string> keys = {
      "schema_version", "tool",          "mode",          "exit_code",       "exit_reason",     "error",
      "settings",       "settings_sha256", "settings_file", "qpc_frequency", "adapter",         "umd_version",
      "runtime",        "validation_layer", "output_extent", "internal_extent", "display",       "present",
      "features",       "frames",        "elapsed_s",     "app_cadence_ms",  "gpu_time_ms",     "sim_time_ms",
      "present_call_ms", "display_interval", "pso",        "self_policy",     "clock",           "markers",
      "sim",            "headless",
  };
  return keys;
}

RunResult run(const RunOptions& options) {
  Renderer r(options);
  return r.run();
}

}  // namespace vi::refrender
