// Feature registry and seams: the four native features are registered and selected by default; registration
// rejects duplicates; an unavailable feature is exit 5, an unmet requirement exit 4; a feature registered from
// this test (static Registrar and register_feature) is selectable and is driven by the renderer end to end
// (upscaler seam through RenderServices, latency hook markers/sleep/poll filling xell_* columns).
#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/gpu/d3d12_common.h"
#include "vi/gpu/device.h"
#include "vi/refrender/feature.h"
#include "vi/refrender/frame_record.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;

namespace {

// ---- a test upscaler that reuses the core's native compute shader through RenderServices ----------------------
struct UpscaleConstants {
  uint32_t src_srv, dst_uav, src_width, src_height, dst_width, dst_height, pad[10];
};

int g_upscaler_attaches = 0;
int g_upscaler_inits = 0;
int g_upscaler_records = 0;
bool g_attach_saw_device = false;
bool g_attach_heap_refused = false;
bool g_extent_before_attach = false;

class TestUpscaler final : public IUpscaler {
 public:
  // attach() runs before input_extent() with the device and queue usable (an SDK upscaler creates its context here);
  // the descriptor heap does not exist yet, and asking for descriptors must fail cleanly.
  void attach(RenderServices& rs) override {
    ++g_upscaler_attaches;
    g_attach_saw_device = rs.device().d3d() != nullptr && rs.queue() != nullptr;
    try {
      (void)rs.allocate_descriptors(1);
      g_attach_heap_refused = false;
    } catch (const vi::gpu::GpuError&) {
      g_attach_heap_refused = true;
    }
  }
  Extent input_extent(Extent output, const Settings&) const override {
    if (g_upscaler_attaches == 0) g_extent_before_attach = true;
    return {output.width / 2, output.height / 2};
  }
  bool wants_jitter() const override { return true; }
  void init(RenderServices& rs, Extent input, Extent output) override {
    ++g_upscaler_inits;
    pso_ = rs.compute_pso(rs.core_shader(CoreShader::UpscaleNativeCS));
    const DescriptorSlot d = rs.allocate_descriptors(2);  // features may take descriptors from the core heap
    slot_ok_ = d.cpu.ptr != 0 && rs.descriptor_increment() > 0;
    in_ = input;
    out_ = output;
  }
  void record(const UpscaleInputs& in) override {
    ++g_upscaler_records;
    jitter_seen_ |= (in.jitter_x != 0.0f || in.jitter_y != 0.0f);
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
    d["test_upscaler"] = true;
    d["descriptor_slot_ok"] = slot_ok_;
    d["jitter_seen"] = jitter_seen_;
    d["input_width"] = in_.width;
    return d;
  }

 private:
  vi::gpu::ComPtr<ID3D12PipelineState> pso_;
  bool slot_ok_ = false;
  bool jitter_seen_ = false;
  Extent in_{}, out_{};
};

const Registrar kUpscalerReg(FeatureKind::Upscaler, "test_half", [] { return std::make_unique<TestUpscaler>(); },
                             FeatureTraits{.setting_value = "test_half", .description = "test: half resolution"});

// ---- a test latency hook that logs the call sequence and fills xell_* -----------------------------------------
std::vector<std::string> g_events;

class TestHook final : public ILatencyHook {
 public:
  // The core hands out this very hook through RenderServices::latency_hook() (a present path connects to it).
  void init(RenderServices& rs) override { g_events.push_back(&rs.latency_hook() == this ? "init" : "init+foreign"); }
  void sleep(uint32_t id) override { g_events.push_back("sleep " + std::to_string(id)); }
  void marker(LatencyMarker m, uint32_t id) override {
    g_events.push_back("marker " + std::to_string(static_cast<int>(m)) + " " + std::to_string(id));
  }
  void poll(FrameRecordView v) override {
    for (FrameRecord& r : v.records) {
      if (r.xell) continue;
      XellTimes x;
      x.frame_id = r.frame_id;
      x.sim_start_ns = 1000ull * r.frame_id;
      r.xell = x;
    }
  }
};

// ---- a feature whose factory returns the wrong interface ----------------------------------------------------
class NotAStreamer final : public IFeature {};

}  // namespace

VI_TEST(natives_registered_and_selected_by_default) {
  VI_CHECK_EQ(setting_key(FeatureKind::Upscaler), std::string_view("upscaler"));
  VI_CHECK_EQ(setting_key(FeatureKind::PresentPath), std::string_view("frame_gen"));
  VI_CHECK_EQ(setting_key(FeatureKind::LatencyHook), std::string_view("xell"));
  VI_CHECK_EQ(setting_key(FeatureKind::Streamer), std::string_view("streaming"));
  const Settings s;
  VI_CHECK_EQ(selected_feature(FeatureKind::Upscaler, s).name, std::string("native"));
  VI_CHECK_EQ(selected_feature(FeatureKind::PresentPath, s).name, std::string("dxgi"));
  VI_CHECK_EQ(selected_feature(FeatureKind::LatencyHook, s).name, std::string("null_latency"));
  VI_CHECK_EQ(selected_feature(FeatureKind::Streamer, s).name, std::string("null_streamer"));
  VI_CHECK(find_feature_by_name(FeatureKind::Upscaler, "native") == find_feature(FeatureKind::Upscaler, "native"));
  for (const FeatureRegistration* r : registered_features()) VI_CHECK(r->factory != nullptr);
  // Factories create the right interfaces.
  VI_CHECK(create_selected<IUpscaler>(FeatureKind::Upscaler, s) != nullptr);
  VI_CHECK(create_selected<IPresentPath>(FeatureKind::PresentPath, s) != nullptr);
  VI_CHECK(create_selected<ILatencyHook>(FeatureKind::LatencyHook, s) != nullptr);
  VI_CHECK(create_selected<IStreamer>(FeatureKind::Streamer, s) != nullptr);
  // Native upscaler extent follows render_scale.
  Settings half;
  half.set("render_scale", 0.5);
  const Extent e = create_selected<IUpscaler>(FeatureKind::Upscaler, half)->input_extent({1920, 1200}, half);
  VI_CHECK(e == (Extent{960, 600}));
  // The static registrar in this file worked; listings are sorted and deterministic.
  VI_CHECK(kUpscalerReg.registered);
  const auto ups = registered_features(FeatureKind::Upscaler);
  VI_CHECK(std::is_sorted(ups.begin(), ups.end(), [](const FeatureRegistration* a, const FeatureRegistration* b) {
    return a->traits.setting_value < b->traits.setting_value;
  }));
}

VI_TEST(duplicates_rejected) {
  auto factory = [] { return std::make_unique<TestUpscaler>(); };
  VI_CHECK(!register_feature(FeatureKind::Upscaler, "native", factory));                       // same name
  VI_CHECK(!register_feature(FeatureKind::Upscaler, "other_name", factory, {.setting_value = "native"}));  // same value
  VI_CHECK(!register_feature(FeatureKind::Upscaler, "", factory));                             // empty name
  VI_CHECK(!register_feature(FeatureKind::Upscaler, "no_factory", nullptr));                   // no factory
  // Another kind may reuse a value ("off" exists for three kinds).
  VI_CHECK(find_feature(FeatureKind::LatencyHook, "off") && find_feature(FeatureKind::Streamer, "off"));
}

VI_TEST(unavailable_is_exit_5_and_listed_in_schema) {
  VI_REQUIRE(register_feature(FeatureKind::Streamer, "test_unavail", [] { return std::unique_ptr<IFeature>(); },
                              {.setting_value = "test_unavail",
                               .probe = [] { return FeatureAvailability{false, "test DLL missing"}; }}));
  Settings s;
  s.set("streaming", "test_unavail");
  int code = 0;
  std::string msg;
  try {
    validate_features(s);
  } catch (const RefrenderError& e) {
    code = e.exit_code();
    msg = e.what();
  }
  VI_CHECK_EQ(code, kExitFeatureUnavailable);
  VI_CHECK(msg.find("test DLL missing") != std::string::npos);
  // The schema lists it as unavailable, with the reason.
  bool listed = false;
  for (const vi::json::Value& f : *dump_settings_schema().find("features")->as_array()) {
    if (*f.find("name")->as_string() == "test_unavail") {
      listed = true;
      VI_CHECK(!f.find("available")->as_bool().value_or(true));
      VI_CHECK(*f.find("reason")->as_string() == "test DLL missing");
    }
  }
  VI_CHECK(listed);
  // A probe that throws reports unavailable instead of escaping.
  VI_REQUIRE(register_feature(FeatureKind::Streamer, "test_throws", [] { return std::unique_ptr<IFeature>(); },
                              {.setting_value = "test_throws",
                               .probe = []() -> FeatureAvailability { throw std::runtime_error("boom"); }}));
  VI_CHECK(!find_feature(FeatureKind::Streamer, "test_throws")->availability().available);
}

VI_TEST(unmet_requirement_is_exit_4) {
  VI_REQUIRE(register_feature(FeatureKind::PresentPath, "test_fg", [] { return std::unique_ptr<IFeature>(); },
                              {.setting_value = "test_fg", .requirements = {{"xell", "on"}}}));
  Settings s;
  s.set("frame_gen", "test_fg");
  int code = 0;
  try {
    validate_features(s);
  } catch (const RefrenderError& e) {
    code = e.exit_code();
  }
  VI_CHECK_EQ(code, kExitSettingsInvalid);
  const vi::json::Value schema = dump_settings_schema();
  bool req_listed = false;
  for (const vi::json::Value& k : *schema.find("keys")->as_array()) {
    if (*k.find("name")->as_string() != "frame_gen") continue;
    for (const vi::json::Value& v : *k.find("values")->as_array())
      if (*v.find("name")->as_string() == "test_fg")
        req_listed = v.find("requires")->as_array()->size() == 1;
  }
  VI_CHECK(req_listed);
}

VI_TEST(wrong_interface_is_a_logic_error) {
  VI_REQUIRE(register_feature(FeatureKind::Streamer, "test_wrong", [] { return std::make_unique<NotAStreamer>(); },
                              {.setting_value = "test_wrong"}));
  Settings s;
  s.set("streaming", "test_wrong");
  bool threw = false;
  try {
    (void)create_selected<IStreamer>(FeatureKind::Streamer, s);
  } catch (const std::logic_error&) {
    threw = true;
  }
  VI_CHECK(threw);
}

VI_TEST(registered_features_drive_a_headless_run) {
  ensure_test_data_dir();
  VI_REQUIRE(register_feature(FeatureKind::LatencyHook, "test_hook", [] { return std::make_unique<TestHook>(); },
                              {.setting_value = "test_hook"}));
  g_events.clear();
  g_upscaler_attaches = g_upscaler_inits = g_upscaler_records = 0;
  g_attach_saw_device = g_attach_heap_refused = g_extent_before_attach = false;
  Settings s = light_settings();
  s.set("upscaler", "test_half");
  s.set("xell", "test_hook");
  RunOptions o = headless_options(s, 6, 128, 80);
  o.warmup_frames = 2;
  const RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  VI_CHECK_EQ(g_upscaler_attaches, 1);
  VI_CHECK(g_attach_saw_device);
  VI_CHECK(g_attach_heap_refused);
  VI_CHECK(!g_extent_before_attach);
  VI_CHECK_EQ(g_upscaler_inits, 1);
  VI_CHECK_EQ(g_upscaler_records, 8);  // warmup + measured
  const vi::json::Value* ie = r.summary.find("internal_extent");
  VI_CHECK(ie && ie->find("width")->as_uint64() == 64u && ie->find("height")->as_uint64() == 40u);
  const vi::json::Value* up = r.summary.find("features")->find("upscaler");
  VI_CHECK(*up->find("name")->as_string() == "test_half");
  VI_CHECK(up->find("state")->find("descriptor_slot_ok")->as_bool().value_or(false));
  VI_CHECK(up->find("state")->find("jitter_seen")->as_bool().value_or(false));
  for (const FrameRecord& f : r.records) {
    VI_CHECK_EQ(f.upscaler, std::string("test_half"));
    VI_CHECK(f.xell.has_value() && f.xell->frame_id == f.frame_id);
  }
  // Call order per frame: sleep, then the simulation and submit markers (headless: no present markers).
  VI_REQUIRE(!g_events.empty());
  VI_CHECK_EQ(g_events.front(), std::string("init"));  // headless: no swap chain
  for (uint32_t id = 0; id < 8; ++id) {
    const auto it = std::find(g_events.begin(), g_events.end(), "sleep " + std::to_string(id));
    VI_REQUIRE(it != g_events.end());
    const std::string ids = " " + std::to_string(id);
    VI_REQUIRE(std::distance(it, g_events.end()) >= 5);
    VI_CHECK_EQ(*(it + 1), "marker 0" + ids);  // SimulationStart
    VI_CHECK_EQ(*(it + 2), "marker 1" + ids);  // SimulationEnd
    VI_CHECK_EQ(*(it + 3), "marker 2" + ids);  // RenderSubmitStart
    VI_CHECK_EQ(*(it + 4), "marker 3" + ids);  // RenderSubmitEnd
  }
  // The CSV carries the hook's xell_* values.
  const std::string csv = frames_to_csv(r.records);
  VI_CHECK(csv.find(",test_half,") != std::string::npos);
}

// ---- a failing setup tears down only what it brought up ----------------------------------------------------------
namespace {

std::vector<std::string> g_lifecycle;

class ThrowingAttachUpscaler final : public IUpscaler {
 public:
  void attach(RenderServices&) override {
    g_lifecycle.push_back("upscaler_attach");
    throw std::runtime_error("SDK context creation failed (test)");
  }
  Extent input_extent(Extent output, const Settings&) const override { return output; }
  void init(RenderServices&, Extent, Extent) override { g_lifecycle.push_back("upscaler_init"); }
  void record(const UpscaleInputs&) override {}
  void shutdown() override { g_lifecycle.push_back("upscaler_shutdown"); }
};

class LifecycleHook final : public ILatencyHook {
 public:
  void init(RenderServices&) override { g_lifecycle.push_back("latency_init"); }
  void shutdown() override { g_lifecycle.push_back("latency_shutdown"); }
};

}  // namespace

VI_TEST(failed_setup_shuts_down_only_started_features) {
  ensure_test_data_dir();
  VI_REQUIRE(register_feature(FeatureKind::Upscaler, "test_throwing_attach",
                              [] { return std::make_unique<ThrowingAttachUpscaler>(); },
                              {.setting_value = "test_throwing_attach"}));
  VI_REQUIRE(register_feature(FeatureKind::LatencyHook, "test_lifecycle",
                              [] { return std::make_unique<LifecycleHook>(); }, {.setting_value = "test_lifecycle"}));
  g_lifecycle.clear();
  Settings s = light_settings();
  s.set("upscaler", "test_throwing_attach");
  s.set("xell", "test_lifecycle");
  const RunResult r = run(headless_options(s, 4, 64, 40));
  if (r.exit_code == kExitError && r.error.rfind("no hardware D3D12 adapter", 0) == 0) VI_SKIP(r.error);
  VI_CHECK_EQ(r.exit_code, kExitError);
  VI_CHECK(r.error.find("SDK context creation failed") != std::string::npos);
  // attach() was made (and threw): the upscaler is shut down; the hook was never initialised: no shutdown either.
  const std::vector<std::string> want = {"upscaler_attach", "upscaler_shutdown"};
  if (g_lifecycle != want)
    for (const std::string& e : g_lifecycle) std::printf("  lifecycle: %s\n", e.c_str());
  VI_CHECK(g_lifecycle == want);
}
