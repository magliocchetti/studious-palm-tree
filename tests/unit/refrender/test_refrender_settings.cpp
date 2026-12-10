// Settings schema v1: defaults, strict parsing (duplicates, unknown keys, types, ranges), --set overrides, feature
// validation exit codes, the default settings file and the effective-settings hash. No GPU needed.
#include <filesystem>
#include <string>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/sha256.h"
#include "vi/refrender/feature.h"
#include "vi/refrender/settings.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;

namespace {

// Runs fn, returns the exit code of the RefrenderError it throws (0 when it does not throw).
template <class F>
int exit_code_of(F&& fn) {
  try {
    fn();
  } catch (const RefrenderError& e) {
    return e.exit_code();
  }
  return 0;
}

}  // namespace

VI_TEST(defaults_match_the_schema_table) {
  const Settings s;
  VI_CHECK_EQ(s.number("render_scale"), 1.0);
  VI_CHECK_EQ(s.text("output_mode"), std::string("borderless"));
  VI_CHECK_EQ(s.integer("width"), 0);
  VI_CHECK_EQ(s.integer("vsync"), 1);
  VI_CHECK_EQ(s.integer("max_frame_latency"), 1);
  VI_CHECK_EQ(s.integer("frame_cap_hz"), 0);
  VI_CHECK_EQ(s.integer("object_count"), 20000);
  VI_CHECK_EQ(s.integer("shading_iterations"), 32);
  VI_CHECK_EQ(s.integer("particle_count"), 262144);
  VI_CHECK_EQ(s.integer("cpu_workers"), 3);
  VI_CHECK_EQ(s.integer("cpu_sim_iterations"), 2000);
  VI_CHECK_EQ(s.integer("path_frames"), 1800);
  VI_CHECK_EQ(s.text("upscaler"), std::string("native"));
  VI_CHECK_EQ(s.text("xess_quality"), std::string("balanced"));
  VI_CHECK_EQ(s.text("frame_gen"), std::string("off"));
  VI_CHECK_EQ(s.text("xell"), std::string("off"));
  VI_CHECK_EQ(s.text("streaming"), std::string("off"));
  VI_CHECK_EQ(s.text("pso_cache"), std::string("on"));
  VI_CHECK_EQ(s.text("barriers"), std::string("enhanced"));
  VI_CHECK_EQ(s.text("pm_markers"), std::string("on"));
  VI_CHECK_EQ(s.text("self_cpu_sets"), std::string("none"));
  VI_CHECK_EQ(s.text("self_qos"), std::string("default"));
  VI_CHECK_EQ(s.text("self_priority"), std::string("normal"));
  VI_CHECK_EQ(s.integer("seed"), 1);
  // to_json has exactly the schema keys, in order.
  const vi::json::Value j = s.to_json();
  const vi::json::Object* o = j.as_object();
  VI_REQUIRE(o);
  VI_REQUIRE(o->size() == setting_defs().size());
  for (size_t i = 0; i < o->size(); ++i) VI_CHECK_EQ((*o)[i].first, std::string(setting_defs()[i].name));
}

VI_TEST(parse_partial_file_keeps_defaults) {
  const Settings s = parse_settings(R"({"schema_version": 1, "render_scale": 0.5, "vsync": 0, "barriers": "legacy"})");
  VI_CHECK_EQ(s.number("render_scale"), 0.5);
  VI_CHECK_EQ(s.integer("vsync"), 0);
  VI_CHECK_EQ(s.text("barriers"), std::string("legacy"));
  VI_CHECK_EQ(s.integer("object_count"), 20000);
  // Integers are accepted for number keys; a UTF-8 BOM is accepted.
  const Settings b = parse_settings("\xEF\xBB\xBF{\"render_scale\": 1}");
  VI_CHECK_EQ(b.number("render_scale"), 1.0);
  VI_CHECK(parse_settings("{}").to_json() == Settings().to_json());
}

VI_TEST(strict_parsing_rejects_with_exit_4) {
  const char* bad[] = {
      R"({"vsync": 1, "vsync": 0})",          // duplicate key
      R"({"no_such_key": 1})",                 // unknown key
      R"({"schema_version": 2})",              // wrong schema
      R"({"schema_version": 1.0})",            // schema_version must be an integer
      R"([1, 2])",                             // not an object
      R"({"vsync": true})",                    // wrong type
      R"({"object_count": 1.5})",              // integer key given a fraction
      R"({"object_count": 200001})",           // above range
      R"({"object_count": 0})",                // below range
      R"({"render_scale": 0.2})",              // below range
      R"({"render_scale": "1.0"})",            // string for a number
      R"({"seed": 4294967296})",               // above uint32
      R"({"output_mode": "fullscreen"})",      // not in the enum
      R"({"upscaler": ""})",                   // empty feature value
      R"({"upscaler": 3})",                    // feature value must be a string
      R"({"render_scale": 1.0,})",             // trailing comma (strict JSON)
      "",                                      // empty
  };
  for (const char* t : bad) {
    const int code = exit_code_of([&] { (void)parse_settings(t); });
    if (code != kExitSettingsInvalid) std::printf("  not rejected with 4: %s (got %d)\n", t, code);
    VI_CHECK_EQ(code, kExitSettingsInvalid);
  }
  // Range limits themselves are valid.
  VI_CHECK_EQ(parse_settings(R"({"seed": 4294967295})").integer("seed"), 4294967295LL);
  VI_CHECK_EQ(parse_settings(R"({"render_scale": 0.25})").number("render_scale"), 0.25);
  VI_CHECK_EQ(parse_settings(R"({"particle_count": 0})").integer("particle_count"), 0);
}

VI_TEST(overrides_parse_by_type) {
  Settings s;
  apply_overrides(s, {"render_scale=0.75", "object_count=123", "upscaler=native", "output_mode=windowed"});
  VI_CHECK_EQ(s.number("render_scale"), 0.75);
  VI_CHECK_EQ(s.integer("object_count"), 123);
  VI_CHECK_EQ(s.text("output_mode"), std::string("windowed"));
  const char* bad[] = {"nokey=1", "=1", "render_scale", "object_count=abc", "object_count=1e3", "object_count=",
                       "render_scale=2", "barriers=fast", "vsync=0x1"};
  for (const char* b : bad) {
    Settings t;
    const int code = exit_code_of([&] { apply_overrides(t, {b}); });
    if (code != kExitSettingsInvalid) std::printf("  override not rejected with 4: %s (got %d)\n", b, code);
    VI_CHECK_EQ(code, kExitSettingsInvalid);
  }
}

VI_TEST(feature_values_are_checked_against_the_registry) {
  Settings s;
  VI_CHECK_EQ(exit_code_of([&] { validate_features(s); }), 0);
  for (const char* kv : {"upscaler=__not_registered__", "frame_gen=__not_registered__", "xell=__not_registered__",
                         "streaming=__not_registered__"}) {
    Settings t;
    apply_overrides(t, {kv});
    std::string msg;
    int code = 0;
    try {
      validate_features(t);
    } catch (const RefrenderError& e) {
      code = e.exit_code();
      msg = e.what();
    }
    VI_CHECK_EQ(code, kExitFeatureUnavailable);
    VI_CHECK(msg.find("registered values") != std::string::npos);  // lists what is registered
  }
  Settings u;
  apply_overrides(u, {"upscaler=__not_registered__"});
  try {
    validate_features(u);
  } catch (const RefrenderError& e) {
    VI_CHECK(std::string(e.what()).find("native") != std::string::npos);
  }
}

VI_TEST(effective_hash_and_copies) {
  Settings a, b;
  VI_CHECK_EQ(a.effective_sha256(), b.effective_sha256());
  VI_CHECK_EQ(a.effective_sha256().size(), size_t{64});
  b.set("render_scale", 0.5);
  VI_CHECK(a.effective_sha256() != b.effective_sha256());
  // to_json() is a deep copy: editing it never changes the settings.
  vi::json::Value j = a.to_json();
  j["render_scale"] = 0.25;
  VI_CHECK_EQ(a.number("render_scale"), 1.0);
  // The same values in a different file layout hash identically.
  const Settings c = parse_settings(R"({"vsync": 0, "render_scale": 0.5})");
  const Settings d = parse_settings("{\n  \"render_scale\": 0.50,\n  \"vsync\": 0\n}");
  VI_CHECK_EQ(c.effective_sha256(), d.effective_sha256());
}

VI_TEST(default_file_is_created_once_and_overrides_never_touch_it) {
  const std::filesystem::path dir = vi::refrender::test::ensure_test_data_dir();
  const std::filesystem::path file = default_settings_path();
  VI_CHECK(file.parent_path().parent_path() == dir);
  std::error_code ec;
  std::filesystem::remove(file, ec);

  const LoadedSettings first = load_settings(std::nullopt, {});
  VI_CHECK(first.file_created);
  VI_CHECK(!first.file_existed);
  VI_CHECK(std::filesystem::exists(file));
  auto bytes = vi::fs::read_file(file);
  VI_REQUIRE(bytes.has_value());
  VI_CHECK_EQ(first.file_sha256, vi::sha256_hex(*bytes));
  VI_CHECK_EQ(*bytes, default_settings_file_text());
  VI_CHECK(first.settings.to_json() == Settings().to_json());

  const LoadedSettings second = load_settings(std::nullopt, {"render_scale=0.5"});
  VI_CHECK(!second.file_created);
  VI_CHECK(second.file_existed);
  VI_CHECK_EQ(second.settings.number("render_scale"), 0.5);
  auto after = vi::fs::read_file(file);
  VI_REQUIRE(after.has_value());
  VI_CHECK_EQ(vi::sha256_hex(*after), first.file_sha256);  // --set never edits the file

  // A file edited the way vi_tune's JSON-pointer editor would.
  VI_REQUIRE(vi::fs::atomic_write(file, std::string(R"({"schema_version": 1, "shading_iterations": 64})")).has_value());
  const LoadedSettings third = load_settings(std::nullopt, {});
  VI_CHECK_EQ(third.settings.integer("shading_iterations"), 64);
  VI_REQUIRE(vi::fs::atomic_write(file, std::string(R"({"shading_iterations": 64, "shading_iterations": 8})")).has_value());
  VI_CHECK_EQ(exit_code_of([] { (void)load_settings(std::nullopt, {}); }), kExitSettingsInvalid);
  std::filesystem::remove(file, ec);

  // An explicit path must exist.
  VI_CHECK_EQ(exit_code_of([&] { (void)load_settings(dir / "missing.json", {}); }), kExitSettingsInvalid);
  // create_default = false leaves the directory alone.
  const LoadedSettings none = load_settings(std::nullopt, {}, false);
  VI_CHECK(!none.file_created && !std::filesystem::exists(file));
  VI_CHECK(none.file_sha256.empty());
}

VI_TEST(default_file_text_round_trips) {
  const auto parsed = vi::json::parse(default_settings_file_text());
  VI_REQUIRE(parsed.has_value());
  VI_CHECK(parsed->find("schema_version") != nullptr);
  VI_CHECK(parse_settings(default_settings_file_text()).to_json() == Settings().to_json());
}
