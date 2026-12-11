// --dump-settings-schema: the runtime contract vi_tune reads. Every key appears with its default, type and
// range/enum; the native feature values are present and available; refrender.exe prints exactly the library's
// document. Also checks the CLI exit-code contract for bad input (no GPU work is started for those).
#include <string>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/json_read.h"
#include "vi/refrender/feature.h"
#include "vi/refrender/settings.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using vi::json::Value;

namespace {

const Value* key_entry(const Value& schema, std::string_view name) {
  const Value* keys = schema.find("keys");
  if (!keys || !keys->as_array()) return nullptr;
  for (const Value& k : *keys->as_array())
    if (const Value* n = k.find("name"); n && n->as_string() && *n->as_string() == name) return &k;
  return nullptr;
}

bool has_value(const Value& key, std::string_view value, std::string_view feature) {
  const Value* values = key.find("values");
  if (!values || !values->as_array()) return false;
  for (const Value& v : *values->as_array()) {
    const Value* n = v.find("name");
    const Value* f = v.find("feature");
    const Value* a = v.find("available");
    if (n && f && a && n->as_string() && *n->as_string() == value && f->as_string() && *f->as_string() == feature &&
        a->as_bool().value_or(false))
      return true;
  }
  return false;
}

}  // namespace

VI_TEST(every_key_with_default_type_and_pointer) {
  const Value schema = dump_settings_schema();
  VI_CHECK(schema.find("schema_version") && schema.find("schema_version")->as_int64() == 1);
  VI_CHECK(schema.find("settings_file") && schema.find("exit_codes") && schema.find("features"));
  const Settings defaults;
  for (const SettingDef& d : setting_defs()) {
    const Value* k = key_entry(schema, d.name);
    VI_REQUIRE(k);
    const Value* def = k->find("default");
    VI_REQUIRE(def);
    VI_CHECK(*def == defaults.value(d.name));
    VI_CHECK(*def == d.default_value);
    const Value* type = k->find("type");
    VI_CHECK(type && type->as_string() && *type->as_string() == to_string(d.type));
    const Value* ptr = k->find("json_pointer");
    VI_CHECK(ptr && ptr->as_string() && *ptr->as_string() == "/" + std::string(d.name));
    const Value* fb = k->find("feature_backed");
    VI_CHECK(fb && fb->as_bool() == d.feature.has_value());
    if (d.type == SettingType::Enum) {
      const Value* en = k->find("enum");
      VI_REQUIRE(en && en->as_array());
      bool default_listed = false;
      for (const Value& e : *en->as_array()) default_listed |= (e == *def);
      VI_CHECK(default_listed);  // the default is always a legal value
    } else {
      const Value* range = k->find("range");
      VI_REQUIRE(range && range->as_array() && range->as_array()->size() == 2);
      VI_CHECK((*range->as_array())[0].as_double() == d.min);
      VI_CHECK((*range->as_array())[1].as_double() == d.max);
    }
  }
  // No extra keys beyond the schema table.
  VI_CHECK_EQ(schema.find("keys")->as_array()->size(), setting_defs().size());
}

VI_TEST(native_feature_values_present_and_available) {
  const Value schema = dump_settings_schema();
  const Value* up = key_entry(schema, "upscaler");
  const Value* fg = key_entry(schema, "frame_gen");
  const Value* xl = key_entry(schema, "xell");
  const Value* st = key_entry(schema, "streaming");
  VI_REQUIRE(up && fg && xl && st);
  VI_CHECK(has_value(*up, "native", "native"));
  VI_CHECK(has_value(*fg, "off", "dxgi"));
  VI_CHECK(has_value(*xl, "off", "null_latency"));
  VI_CHECK(has_value(*st, "off", "null_streamer"));
  VI_CHECK(up->find("feature_kind") && *up->find("feature_kind")->as_string() == "upscaler");
  // The features list carries every registration with its setting mapping.
  size_t natives = 0;
  for (const Value& f : *schema.find("features")->as_array()) {
    const std::string name = *f.find("name")->as_string();
    if (name == "native" || name == "dxgi" || name == "null_latency" || name == "null_streamer") {
      ++natives;
      VI_CHECK(f.find("available")->as_bool().value_or(false));
      VI_CHECK(f.find("setting_key") && f.find("setting_value"));
    }
  }
  VI_CHECK_EQ(natives, size_t{4});
}

VI_TEST(exe_prints_the_same_document) {
  vi::refrender::test::ensure_test_data_dir();
  auto r = vi::refrender::test::run_refrender_exe(L"--dump-settings-schema");
  VI_REQUIRE(r.has_value());
  VI_CHECK_EQ(r->exit_code, 0ul);
  const auto parsed = vi::json::parse(r->out);
  if (!parsed) std::printf("  stdout is not JSON: %s\n", vi::json::to_string(parsed.error()).c_str());
  VI_REQUIRE(parsed.has_value());
  VI_CHECK(*parsed == dump_settings_schema());
}

VI_TEST(exe_exit_codes_for_bad_input) {
  vi::refrender::test::ensure_test_data_dir();
  auto unknown_flag = vi::refrender::test::run_refrender_exe(L"--no-such-flag");
  VI_REQUIRE(unknown_flag.has_value());
  VI_CHECK_EQ(unknown_flag->exit_code, static_cast<DWORD>(kExitUsage));
  auto unknown_key = vi::refrender::test::run_refrender_exe(L"--set no_such_key=1 --headless 1");
  VI_REQUIRE(unknown_key.has_value());
  VI_CHECK_EQ(unknown_key->exit_code, static_cast<DWORD>(kExitSettingsInvalid));
  auto out_of_range = vi::refrender::test::run_refrender_exe(L"--set render_scale=3 --headless 1");
  VI_REQUIRE(out_of_range.has_value());
  VI_CHECK_EQ(out_of_range->exit_code, static_cast<DWORD>(kExitSettingsInvalid));
  auto unregistered = vi::refrender::test::run_refrender_exe(L"--set upscaler=__not_registered__ --headless 1");
  VI_REQUIRE(unregistered.has_value());
  VI_CHECK_EQ(unregistered->exit_code, static_cast<DWORD>(kExitFeatureUnavailable));
  auto missing_file = vi::refrender::test::run_refrender_exe(L"--settings no_such_settings_file.json --headless 1");
  VI_REQUIRE(missing_file.has_value());
  VI_CHECK_EQ(missing_file->exit_code, static_cast<DWORD>(kExitSettingsInvalid));
  // Unbounded or non-finite fixed-work values are usage errors (no immediate "timeout" with 0 frames).
  for (const wchar_t* bad : {L"--headless 1 --max-seconds inf", L"--headless 1 --max-seconds nan",
                             L"--headless 1 --max-seconds 1e300", L"--bench-frames 1000000000001",
                             L"--bench-loops 1000000001", L"--headless 0", L"--headless 1 --post-roll-frames 2",
                             L"--post-roll-frames 10001", L"--post-roll-frames -1"}) {
    auto r = vi::refrender::test::run_refrender_exe(bad);
    VI_REQUIRE(r.has_value());
    if (r->exit_code != static_cast<DWORD>(kExitUsage)) std::printf("  '%ls' -> exit %lu\n", bad, r->exit_code);
    VI_CHECK_EQ(r->exit_code, static_cast<DWORD>(kExitUsage));
  }
}
