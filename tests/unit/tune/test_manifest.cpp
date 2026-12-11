// Game manifests: strict schema, loader rules, provenance write policy, overlays, shipped manifests, cli_schema knobs.
#include <filesystem>
#include <string>

#include "tune_fakes.h"
#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/adapter.h"
#include "vi/tune/manifest.h"
#include "vi/tune/settings_txn.h"

using namespace vi;
using namespace vi::tune;

namespace {

// A minimal valid manifest; tests patch it with string replacement.
const std::string kBase = R"({
  "schema": 1,
  "id": "demo",
  "display_name": "Demo",
  "process_match": {"image_names": ["demo.exe"], "provenance": "in-tree", "fallback": "launched_process"},
  "anti_cheat": {"vendor": "none", "kernel": false, "max_tier": "T3", "provenance": "in-tree"},
  "settings_files": [{"role": "primary", "format": "json_pointer", "path": "{DATA_DIR}/demo/settings.json", "provenance": "in-tree"}],
  "knobs": {
    "scale": {"file": "primary", "locator": "/scale", "range": [0.25, 1.0], "default": 1.0, "provenance": "in-tree"},
    "mode": {"file": "primary", "locator": "/mode", "values": ["a", "b"], "provenance": "unverified", "source": "a forum post"},
    "count": {"file": "primary", "locator": "/count", "type": "integer", "range": [1, 10], "provenance": "observed-on-this-machine"}
  },
  "launch_modes": {"bench": {"kind": "direct", "default": true, "exe": "{BIN_DIR}/demo.exe", "args": ["--frames", "{frames}"]},
                   "online": {"kind": "forbidden_for_sweeps", "reason": "never"}},
  "benchmark": {"kind": "cli", "measure_unit": "frames"},
  "capture": {"preferred": "etw", "fallback": "inproc"},
  "learnable": ["knobs", "process_match", "settings_files"]
})";

std::string patch(std::string s, const std::string& from, const std::string& to) {
  const size_t p = s.find(from);
  if (p == std::string::npos) throw std::runtime_error("patch target not found: " + from);
  return s.replace(p, from.size(), to);
}

bool rejected(const std::string& text) {
  auto m = parse_manifest(text);
  return !m.has_value() && m.error().exit == ExitCode::manifest_invalid;
}

}  // namespace

VI_TEST(manifest_base_parses) {
  auto m = parse_manifest(kBase, "demo");
  VI_REQUIRE(m.has_value());
  VI_CHECK_EQ(m->knobs.size(), 3u);
  VI_CHECK_EQ(m->writable_knob_count(), 2u);  // scale (in-tree) + count (observed); mode is unverified
  VI_CHECK(m->default_launch_mode()->name == "bench");
  VI_CHECK(!parse_manifest(kBase, "other").has_value());  // id must equal the file name
}

VI_TEST(manifest_unknown_keys_rejected) {
  VI_CHECK(rejected(patch(kBase, "\"display_name\": \"Demo\",", "\"display_name\": \"Demo\", \"extra\": 1,")));
  VI_CHECK(rejected(patch(kBase, "\"vendor\": \"none\",", "\"vendor\": \"none\", \"kernal\": false,")));
  VI_CHECK(rejected(patch(kBase, "\"default\": 1.0,", "\"default\": 1.0, \"lokator\": \"/x\",")));
  VI_CHECK(rejected(patch(kBase, "\"kind\": \"cli\",", "\"kind\": \"cli\", \"frames\": 3,")));
  VI_CHECK(rejected(patch(kBase, "\"schema\": 1", "\"schema\": 1, \"schema\": 1")));  // duplicate key
}

VI_TEST(manifest_out_of_range_values_rejected) {
  VI_CHECK(rejected(patch(kBase, "\"max_tier\": \"T3\"", "\"max_tier\": \"T4\"")));
  VI_CHECK(rejected(patch(kBase, "\"schema\": 1", "\"schema\": 2")));
  VI_CHECK(rejected(patch(kBase, "\"default\": 1.0", "\"default\": 1.5")));             // default outside range
  VI_CHECK(rejected(patch(kBase, "\"range\": [0.25, 1.0]", "\"range\": [1.0, 0.25]")));  // min > max
  VI_CHECK(rejected(patch(kBase, "\"range\": [1, 10]", "\"range\": [1.5, 10]")));         // integer bounds
  VI_CHECK(rejected(patch(kBase, "\"preferred\": \"etw\"", "\"preferred\": \"none\"")));
  VI_CHECK(rejected(patch(kBase, "\"provenance\": \"unverified\", \"source\": \"a forum post\"",
                          "\"provenance\": \"documented\"")));  // documented needs a source
  VI_CHECK(rejected(patch(kBase, "\"provenance\": \"in-tree\"}", "\"provenance\": \"guessed\"}")));
  VI_CHECK(rejected(patch(kBase, "\"id\": \"demo\"", "\"id\": \"Demo-1\"")));
  VI_CHECK(rejected(patch(kBase, "\"locator\": \"/scale\"", "\"locator\": \"scale\"")));  // not a JSON pointer
  // benchmark.window: trailing_frames (default) or app_frame_id, the latter only for fixed-work (frames) benchmarks.
  const std::string by_id =
      patch(kBase, "\"measure_unit\": \"frames\"", "\"measure_unit\": \"frames\", \"window\": \"app_frame_id\"");
  VI_CHECK(parse_manifest(by_id).has_value());
  VI_CHECK(rejected(patch(by_id, "\"app_frame_id\"", "\"by_time\"")));
  VI_CHECK(rejected(patch(by_id, "\"measure_unit\": \"frames\"", "\"measure_unit\": \"seconds\"")));
}

VI_TEST(manifest_kernel_anti_cheat_rules) {
  // kernel:true + any direct mode is rejected.
  const std::string kernel = patch(kBase, "\"kernel\": false, \"max_tier\": \"T3\"", "\"kernel\": true, \"max_tier\": \"T2\"");
  VI_CHECK(rejected(kernel));
  // kernel:true + max_tier above T2 is rejected even without a direct mode.
  const std::string manual = patch(kBase,
                                   "\"bench\": {\"kind\": \"direct\", \"default\": true, \"exe\": \"{BIN_DIR}/demo.exe\", "
                                   "\"args\": [\"--frames\", \"{frames}\"]}",
                                   "\"manual\": {\"kind\": \"manual\", \"default\": true}");
  VI_CHECK(parse_manifest(manual).has_value());
  VI_CHECK(rejected(patch(manual, "\"kernel\": false", "\"kernel\": true")));  // T3 + kernel
  VI_CHECK(parse_manifest(patch(patch(manual, "\"kernel\": false", "\"kernel\": true"), "\"T3\"", "\"T2\"")).has_value());
  // A forbidden_for_sweeps mode may not be the default.
  VI_CHECK(rejected(patch(kBase, "\"kind\": \"forbidden_for_sweeps\", \"reason\"", "\"kind\": \"forbidden_for_sweeps\", \"default\": true, \"reason\"")));
}

VI_TEST(manifest_launch_mode_selection) {
  auto m = parse_manifest(kBase);
  VI_REQUIRE(m.has_value());
  VI_CHECK(select_launch_mode(*m, "", false).has_value());
  auto f = select_launch_mode(*m, "online", false);
  VI_CHECK(!f.has_value() && f.error().exit == ExitCode::usage);  // forbidden_for_sweeps never selected
  auto e = select_launch_mode(*m, "", true);
  VI_CHECK(!e.has_value() && e.error().exit == ExitCode::elevated_launch);  // elevated: only manual
  VI_CHECK(!select_launch_mode(*m, "nope", false).has_value());
}

VI_TEST(manifest_write_to_unverified_knob_refused) {
  auto m = parse_manifest(kBase);
  VI_REQUIRE(m.has_value());
  auto r = validate_delta(*m, {{"mode", json::Value("b")}});
  VI_CHECK(!r.has_value() && r.error().exit == ExitCode::usage);
  VI_CHECK(validate_delta(*m, {{"scale", json::Value(0.5)}}).has_value());
  VI_CHECK(validate_delta(*m, {{"count", json::Value(3)}}).has_value());
  VI_CHECK(!validate_delta(*m, {{"scale", json::Value(2.0)}}).has_value());  // out of range
  VI_CHECK(!validate_delta(*m, {{"count", json::Value(2.5)}}).has_value());  // not an integer
  VI_CHECK(!validate_delta(*m, {{"nope", json::Value(1)}}).has_value());
  // The settings planner applies the same rule (and nothing is read for a refused plan).
  fakes::FakeWorld w;
  auto plan = plan_settings(*m, {{"mode", json::Value("a")}}, *w.fs, w.paths());
  VI_CHECK(!plan.has_value());
  // A writable knob whose settings FILE is unverified is refused too, never silently dropped from the plan (which
  // would make a sweep compare identical configurations under different names).
  auto uf = parse_manifest(patch(kBase, "\"path\": \"{DATA_DIR}/demo/settings.json\", \"provenance\": \"in-tree\"",
                                 "\"path\": \"{DATA_DIR}/demo/settings.json\", \"provenance\": \"unverified\""));
  VI_REQUIRE(uf.has_value());
  w.fs->put(L"C:/fake/data/demo/settings.json", "{\"scale\": 1.0}");
  const uint64_t writes = w.fs->writes;
  auto up = plan_settings(*uf, {{"scale", json::Value(0.5)}}, *w.fs, w.paths());
  VI_CHECK(!up.has_value() && up.error().exit == ExitCode::usage);
  VI_CHECK_EQ(w.fs->writes, writes);
  // The same knob in a writable file plans exactly one write.
  auto ok = plan_settings(*m, {{"scale", json::Value(0.5)}}, *w.fs, w.paths());
  VI_REQUIRE(ok.has_value());
  VI_CHECK_EQ(ok->writes(), 1u);
  // Text -> typed values.
  const Knob* scale = m->find_knob("scale");
  VI_CHECK(*parse_knob_value(*scale, "0.5")->as_double() == 0.5);
  VI_CHECK(!parse_knob_value(*scale, "abc").has_value());
  VI_CHECK(*parse_knob_value(*m->find_knob("mode"), "b")->as_string() == "b");
}

VI_TEST(manifest_shipped_gtav_skeletons_have_zero_writable_knobs) {
  // The shipped files alone (fakes::load_shipped_manifest): a local learn-mode overlay never changes this test.
  for (const char* id : {"gtav_enhanced", "gtav_legacy", "_template"}) {
    auto m = fakes::load_shipped_manifest(id);
    if (!m) std::fprintf(stderr, "    %s: %s\n", id, to_string(m.error()).c_str());
    VI_REQUIRE(m.has_value());
    VI_CHECK_EQ(m->writable_knob_count(), 0u);
    VI_CHECK(m->anti_cheat.kernel);
    VI_CHECK(m->anti_cheat.max_tier == procctl::Tier::T2_SetLimited);
    VI_CHECK(m->process_match.image_names.empty());  // learn mode observes it
    VI_CHECK(m->default_launch_mode()->kind == LaunchKind::Manual);
    for (const LaunchMode& l : m->launch_modes) VI_CHECK(l.kind != LaunchKind::Direct && l.kind != LaunchKind::Uri);
    VI_CHECK(m->capture.fallback == CaptureMode::None);
    // Every documented fact carries its citation.
    for (const StoreEntry& s : m->stores) VI_CHECK(s.provenance != Provenance::Documented || !s.source.empty());
  }
  auto en = fakes::load_shipped_manifest("gtav_enhanced");
  VI_REQUIRE(en.has_value());
  VI_CHECK(!select_launch_mode(*en, "online", false).has_value());
  VI_CHECK(en->stores.size() == 1u && en->stores[0].app_id == "3240220");
  // The settings planner and the knob reader never touch an unverified path, even when a file exists there.
  fakes::FakeWorld w;
  w.fs->put(w.documents / "Rockstar Games" / "GTAV Enhanced" / "settings.xml", "<Settings><AAType value=\"1\" /></Settings>");
  auto plan = plan_settings(*en, {}, *w.fs, w.paths());
  VI_REQUIRE(plan.has_value());
  VI_CHECK(plan->files.empty());
  const auto readings = read_knobs(*en, *w.fs, w.paths());
  VI_CHECK_EQ(readings.size(), 3u);
  for (const KnobReading& r : readings) {
    VI_CHECK(r.value.is_null());
    VI_CHECK(r.error.find("unverified") != std::string::npos);
  }
  // Reading the shipped refrender manifest needs knobs_from (none are declared statically).
  auto rr = fakes::load_shipped_manifest("refrender");
  VI_REQUIRE(rr.has_value());
  VI_CHECK(rr->knobs.empty());
  VI_CHECK(rr->knobs_from.has_value());
  VI_CHECK(rr->default_launch_mode()->kind == LaunchKind::Direct);
  VI_CHECK(rr->capture.preferred == CaptureMode::Etw && rr->capture.fallback == CaptureMode::Inproc);
  VI_CHECK_EQ(rr->benchmark.window, std::string("app_frame_id"));  // refrender tags frame i with provider id i
}

VI_TEST(manifest_cli_schema_knobs) {
  auto m = fakes::load_shipped_manifest("refrender");
  VI_REQUIRE(m.has_value());
  json::ParseOptions po;
  auto schema = json::parse(fakes::kRefrenderSchema, po);
  VI_REQUIRE(schema.has_value());
  auto notes = apply_cli_schema(*m, *schema);
  VI_REQUIRE(notes.has_value());
  VI_CHECK_EQ(m->knobs.size(), 7u);
  const Knob* rs = m->find_knob("render_scale");
  VI_REQUIRE(rs != nullptr);
  VI_CHECK(rs->type == KnobType::Number && rs->provenance == Provenance::InTree);
  VI_CHECK(rs->range->first == 0.25 && rs->range->second == 1.0);
  const Knob* up = m->find_knob("upscaler");
  VI_REQUIRE(up != nullptr);
  VI_CHECK_EQ(up->values.size(), 1u);  // "xess" reported unavailable: left out
  VI_CHECK(notes->size() == 1u && (*notes)[0].find("xess") != std::string::npos);
  VI_CHECK(m->find_knob("vsync")->type == KnobType::Integer);
  VI_CHECK(validate_delta(*m, {{"render_scale", json::Value(0.5)}, {"pso_cache", json::Value("cold")}}).has_value());
  VI_CHECK(!validate_delta(*m, {{"upscaler", json::Value("xess")}}).has_value());
  // Through a fake launcher (the real one would run refrender.exe).
  auto m2 = fakes::load_shipped_manifest("refrender");
  fakes::FakeWorld w;
  fakes::FakeLauncher l(w);
  l.schema_json = fakes::kRefrenderSchema;
  VI_REQUIRE(load_knobs_from(*m2, l, w.paths()).has_value());
  VI_CHECK_EQ(m2->knobs.size(), 7u);
  // A malformed schema is refused.
  VI_CHECK(!apply_cli_schema(*m2, *json::parse(R"({"schema_version": 2, "keys": []})", po)).has_value());
}

VI_TEST(manifest_overlay_rules) {
  json::ParseOptions po;
  auto base = json::parse(kBase, po);
  VI_REQUIRE(base.has_value());
  auto ok = json::parse(R"({"schema": 1, "id": "demo",
      "knobs": {"mode": {"file": "primary", "locator": "/mode", "values": ["a", "b"], "provenance": "observed-on-this-machine"}}})", po);
  auto merged = merge_overlay(*base, *ok);
  VI_REQUIRE(merged.has_value());
  auto m = parse_manifest(merged->dump(0));
  VI_REQUIRE(m.has_value());
  VI_CHECK_EQ(m->writable_knob_count(), 3u);  // the unverified knob was confirmed by learn mode
  // Not learnable.
  VI_CHECK(!merge_overlay(*base, *json::parse(R"({"schema": 1, "id": "demo", "anti_cheat": {"vendor": "none"}})", po)).has_value());
  // Wrong provenance.
  VI_CHECK(!merge_overlay(*base, *json::parse(R"({"schema": 1, "id": "demo", "knobs": {"x": {"file": "primary", "locator": "/x",
      "values": [1], "provenance": "in-tree"}}})", po)).has_value());
  // An in-tree knob cannot be replaced.
  VI_CHECK(!merge_overlay(*base, *json::parse(R"({"schema": 1, "id": "demo", "knobs": {"scale": {"file": "primary", "locator": "/s",
      "values": [1], "provenance": "observed-on-this-machine"}}})", po)).has_value());
  // Id mismatch.
  VI_CHECK(!merge_overlay(*base, *json::parse(R"({"schema": 1, "id": "other"})", po)).has_value());
  // Through load_manifest: <id>.local.json is merged.
  fakes::FakeFileSystem fs;
  fs.put(L"C:/games/demo.json", kBase);
  fs.put(L"C:/games/demo.local.json", ok->dump(0));
  auto lm = load_manifest(fs, L"C:/games", "demo");
  VI_REQUIRE(lm.has_value());
  VI_CHECK(lm->overlay_applied);
  VI_CHECK_EQ(lm->writable_knob_count(), 3u);
}

VI_TEST(manifest_path_templates) {
  PathContext ctx;
  ctx.documents = std::filesystem::path(L"C:/home/Documents");
  ctx.data_dir = std::filesystem::path(L"C:/data");
  ctx.vars["frames"] = "300";
  auto p = expand_path("{KNOWNFOLDER:Documents}/Game/settings.xml", ctx);
  VI_REQUIRE(p.has_value());
  VI_CHECK(p->generic_wstring() == L"C:/home/Documents/Game/settings.xml");
  VI_CHECK(*expand_template("--bench-frames {frames}", ctx) == "--bench-frames 300");
  VI_CHECK(!expand_template("{KNOWNFOLDER:LocalAppData}/x", ctx).has_value());  // unavailable
  VI_CHECK(!expand_template("{NOPE}", ctx).has_value());
  VI_CHECK(!expand_template("{unterminated", ctx).has_value());
}

VI_TEST(manifest_adapter_probe) {
  const auto data = fakes::test_data_dir() / "probe";
  std::error_code ec;
  std::filesystem::remove_all(data, ec);
  fakes::Rig rig;
  UndoJournal journal(data / "journal");
  Services s = rig.services(journal);
  ManifestAdapter refr(s, fakes::load_refrender_for_tests());
  ProbeResult p = refr.probe();
  VI_CHECK(p.launchable);
  VI_CHECK_EQ(p.writable_knobs, 7u);
  VI_REQUIRE(p.install.as_array() && p.install.as_array()->size() == 1u);
  VI_CHECK((*p.install.as_array())[0].find("found")->as_bool() == std::optional<bool>(false));  // no fake refrender.exe
  rig.world.fs->put(L"C:/fake/bin/refrender.exe", "MZ");
  VI_CHECK(refr.probe().install.as_array()->at(0).find("found")->as_bool() == std::optional<bool>(true));
  auto gt = fakes::load_shipped_manifest("gtav_enhanced");
  VI_REQUIRE(gt.has_value());
  ManifestAdapter gta(s, *gt);
  const ProbeResult g = gta.probe();
  VI_CHECK(!g.launchable);  // process_match unknown until learn mode
  VI_CHECK_EQ(g.writable_knobs, 0u);
  VI_CHECK(g.to_json().dump(0).find("vi_tune learn gtav_enhanced") != std::string::npos);
}
