// Windowed smoke run (needs the interactive desktop; exits 77 without one): 120 frames through the DXGI present
// path give 120 CSV rows with strictly increasing qpc_present_begin, and summary.json carries every summary key.
// The window is small, shown without activation (never steals focus) and lives for about two seconds.
// A second case drives the frame-generation seams wave 3 relies on (XeSS-FG + XeLL) with test features: the latency
// hook exists before the swap chain and is shut down after the present path, and every present receives a HUD-less
// colour in the back-buffer format plus the camera, jitter, reset flag and resource state XeSS-FG needs.
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "refrender_test_util.h"
#include "vi/core/csv.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/refrender/feature.h"
#include "vi/refrender/frame_record.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;

namespace {

std::vector<std::string> g_order;  // lifecycle calls of the two test features below, in order
uint32_t g_presents = 0;
uint32_t g_bad_presents = 0;
std::string g_first_problem;
int g_hook_context = 0;  // stands in for an SDK context handle (its address is the handle)

class OrderHook final : public ILatencyHook {
 public:
  void init(RenderServices&) override { g_order.push_back("latency_init"); }
  void* native_handle() const override { return &g_hook_context; }
  void shutdown() override { g_order.push_back("latency_shutdown"); }
};

// A frame-generation stand-in: checks what the core hands a present path, then presents through the registered
// native DXGI path (frame_gen=off), so the window really shows frames.
class FgProbePresent final : public IPresentPath {
 public:
  FgProbePresent() {
    const FeatureRegistration* r = find_feature(FeatureKind::PresentPath, "off");
    std::unique_ptr<IFeature> f = r ? r->factory() : nullptr;
    if (auto* p = dynamic_cast<IPresentPath*>(f.get())) {
      f.release();
      inner_.reset(p);
    }
  }
  bool wants_hudless_color() const override { return true; }
  void create_swap_chain(RenderServices& rs, const SwapChainParams& p) override {
    g_order.push_back(rs.latency_hook().native_handle() == &g_hook_context ? "create_swap_chain+latency_context"
                                                                          : "create_swap_chain");
    if (!inner_) throw std::runtime_error("native DXGI present path not registered");
    inner_->create_swap_chain(rs, p);
  }
  IDXGISwapChain3* swap_chain() override { return inner_ ? inner_->swap_chain() : nullptr; }
  bool tearing_enabled() const override { return inner_ && inner_->tearing_enabled(); }
  PresentOutcome present(const PresentFrame& f) override {
    ++g_presents;
    check(f);
    return inner_->present(f);
  }
  void shutdown() override {
    g_order.push_back("present_shutdown");
    if (inner_) inner_->shutdown();
  }

 private:
  static void problem(const PresentFrame& f, const char* what) {
    ++g_bad_presents;
    if (g_first_problem.empty()) g_first_problem = "frame " + std::to_string(f.frame_id) + ": " + what;
  }
  static void check(const PresentFrame& f) {
    if (!f.hudless_color) return problem(f, "no HUD-less colour");
    const D3D12_RESOURCE_DESC h = f.hudless_color->GetDesc();
    if (h.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || h.Format != DXGI_FORMAT_R8G8B8A8_UNORM ||
        h.Width != f.output.width || h.Height != f.output.height)
      return problem(f, "HUD-less colour is not an RGBA8 texture at the output extent");
    if (!f.depth || !f.motion) return problem(f, "no depth / motion");
    const D3D12_RESOURCE_DESC m = f.motion->GetDesc();
    if (m.Format != DXGI_FORMAT_R16G16_FLOAT || m.Width != f.input.width || m.Height != f.input.height)
      return problem(f, "motion is not R16G16_FLOAT at the input extent");
    if (f.resource_state !=
        (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))
      return problem(f, "unexpected resource_state");
    if (f.reset != (f.frame_id == 0)) return problem(f, "reset flag is not 'first frame only'");
    if (f.jitter_x != 0.0f || f.jitter_y != 0.0f) return problem(f, "jitter without an upscaler asking for it");
    // Column-vector perspective (clip.w = -z_view) and an affine view matrix.
    if (!(f.projection[0] > 0.0f) || !(f.projection[5] > 0.0f) || f.projection[14] != -1.0f ||
        f.projection[15] != 0.0f)
      return problem(f, "projection is not a perspective matrix");
    if (f.view[12] != 0.0f || f.view[13] != 0.0f || f.view[14] != 0.0f || f.view[15] != 1.0f)
      return problem(f, "view is not affine");
  }

  std::unique_ptr<IPresentPath> inner_;
};

const Registrar kFgProbeReg(FeatureKind::PresentPath, "test_fg_probe", [] { return std::make_unique<FgProbePresent>(); },
                            FeatureTraits{.setting_value = "test_fg_probe", .description = "test: FG seam probe"});
const Registrar kOrderHookReg(FeatureKind::LatencyHook, "test_order_hook", [] { return std::make_unique<OrderHook>(); },
                              FeatureTraits{.setting_value = "test_order_hook", .description = "test: lifecycle order"});

}  // namespace

VI_TEST(window_120_frames_rows_and_summary) {
  if (!interactive_desktop()) VI_SKIP("no interactive desktop (locked or non-interactive session)");
  const std::filesystem::path data = ensure_test_data_dir();
  const std::filesystem::path out = data / "window_smoke_out";
  std::error_code ec;
  std::filesystem::remove_all(out, ec);

  Settings s = light_settings();
  s.set("output_mode", "windowed");
  s.set("width", 480);
  s.set("height", 300);
  s.set("vsync", 1);
  RunOptions o;
  o.settings = s;
  o.mode = RunMode::Windowed;
  o.bench_frames = 120;
  o.post_roll_frames = 3;  // presented after the 120 measured frames, never recorded
  o.out_dir = out;
  o.activate_window = false;
  o.max_seconds = 60;  // safety net only
  const RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  VI_CHECK_EQ(r.exit_reason, std::string("completed"));
  VI_REQUIRE(r.records.size() == 120);
  VI_CHECK_EQ(r.frames_rendered, uint64_t{120});
  VI_CHECK_EQ(r.post_roll_rendered, uint64_t{3});
  VI_CHECK_EQ(r.records.back().frame_id, 119u);
  for (size_t i = 0; i < r.records.size(); ++i) {
    const FrameRecord& f = r.records[i];
    VI_CHECK(f.present_hr.has_value() && *f.present_hr >= 0);  // S_OK or DXGI_STATUS_OCCLUDED
    VI_CHECK_EQ(f.fg_frames_presented, 1u);
    VI_CHECK(f.qpc_present_begin <= f.qpc_present_end);
    if (i > 0) VI_CHECK(r.records[i - 1].qpc_present_begin < f.qpc_present_begin);
  }

  // frames_inproc.csv: the documented header and one row per frame.
  auto csv_text = vi::fs::read_file(out / "frames_inproc.csv");
  VI_REQUIRE(csv_text.has_value());
  auto header = vi::csv::read_header(*csv_text);
  VI_REQUIRE(header.has_value());
  VI_CHECK(header->names() == frame_csv_columns());
  int64_t prev_present = INT64_MIN;
  size_t rows = 0;
  bool increasing = true;
  auto n = vi::csv::read(*csv_text, [&](const vi::csv::Row& row) {
    const auto v = row.get("qpc_present_begin");
    const int64_t q = v ? std::stoll(std::string(*v)) : INT64_MIN;
    increasing &= q > prev_present;
    prev_present = q;
    ++rows;
    return true;
  });
  VI_REQUIRE(n.has_value());
  VI_CHECK_EQ(rows, size_t{120});
  VI_CHECK(increasing);

  // summary.json: every key, windowed-mode sections filled.
  auto sum_text = vi::fs::read_file(out / "summary.json");
  VI_REQUIRE(sum_text.has_value());
  auto summary = vi::json::parse(*sum_text);
  VI_REQUIRE(summary.has_value());
  for (const std::string& k : summary_keys()) {
    if (!summary->find(k)) std::printf("  summary.json lacks '%s'\n", k.c_str());
    VI_CHECK(summary->find(k) != nullptr);
  }
  VI_CHECK(summary->find("present")->is_object());
  VI_CHECK(summary->find("display")->is_object());
  VI_CHECK(summary->find("display_interval")->is_object());
  VI_CHECK_EQ(summary->find("frames")->find("measured")->as_uint64().value_or(0), uint64_t{120});
  VI_CHECK_EQ(summary->find("frames")->find("post_roll")->as_uint64().value_or(0), uint64_t{3});
  VI_CHECK(*summary->find("mode")->as_string() == "windowed");
  // Teardown waited for the final present (post-roll frame 122) to be displayed; a fully occluded window may not
  // display, so the outcome is required only without occluded presents.
  const vi::json::Value* fin = summary->find("present")->find("final_present");
  VI_REQUIRE(fin && fin->is_object() && fin->find("displayed"));
  std::printf("  final present: %s\n", fin->dump(0).c_str());
  if (summary->find("present")->find("occluded_presents")->as_uint64().value_or(1) == 0)
    VI_CHECK(fin->find("displayed")->as_bool().value_or(false));
  // No absolute per-user path leaks into the summary.
  wchar_t profile[1024];
  const DWORD pn = GetEnvironmentVariableW(L"USERPROFILE", profile, 1024);
  if (pn > 0 && pn < 1024) {
    auto lower = [](std::string x) {
      for (char& c : x) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return x;
    };
    const std::string p = lower(vi::to_utf8(std::wstring_view(profile, pn)));
    size_t leaks = 0;
    auto walk = [&](auto&& self, const vi::json::Value& v) -> void {
      if (const std::string* str = v.as_string()) leaks += lower(*str).find(p) != std::string::npos;
      if (const vi::json::Array* a = v.as_array())
        for (const auto& e : *a) self(self, e);
      if (const vi::json::Object* ob = v.as_object())
        for (const auto& [k, e] : *ob) self(self, e);
    };
    walk(walk, *summary);
    VI_CHECK_EQ(leaks, size_t{0});
  }
  std::filesystem::remove_all(out, ec);
}

VI_TEST(frame_generation_seams_order_and_present_data) {
  if (!interactive_desktop()) VI_SKIP("no interactive desktop (locked or non-interactive session)");
  ensure_test_data_dir();
  g_order.clear();
  g_presents = g_bad_presents = 0;
  g_first_problem.clear();

  Settings s = light_settings();
  s.set("output_mode", "windowed");
  s.set("width", 320);
  s.set("height", 200);
  s.set("vsync", 1);
  s.set("frame_gen", "test_fg_probe");
  s.set("xell", "test_order_hook");
  RunOptions o;
  o.settings = s;
  o.mode = RunMode::Windowed;
  o.bench_frames = 30;
  o.activate_window = false;
  o.max_seconds = 60;  // safety net only
  const RunResult r = run_or_skip(o);
  VI_REQUIRE(r.exit_code == kExitOk);
  VI_CHECK_EQ(r.records.size(), size_t{30});
  VI_CHECK_EQ(g_presents, 30u);
  if (!g_first_problem.empty()) std::printf("  %u bad presents, first: %s\n", g_bad_presents, g_first_problem.c_str());
  VI_CHECK_EQ(g_bad_presents, 0u);
  // The latency hook (and its SDK context) exists before the swap chain and is torn down after the present path.
  const std::vector<std::string> want = {"latency_init", "create_swap_chain+latency_context", "present_shutdown",
                                         "latency_shutdown"};
  if (g_order != want)
    for (const std::string& e : g_order) std::printf("  order: %s\n", e.c_str());
  VI_CHECK(g_order == want);
}
