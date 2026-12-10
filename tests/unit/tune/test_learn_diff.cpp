// Learn mode on fakes: the settings diff finds the one changed XML attribute (and JSON value), the process observer
// finds the new foreground process and its launcher chain, and the proposed overlay validates against the shipped
// GTA V skeleton without any game file being written. No real Documents folder or game is touched.
#include <filesystem>
#include <string>

#include "tune_fakes.h"
#include "vi/core/fs.h"
#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/tune/learn.h"
#include "vi/tune/manifest.h"

using namespace vi;
using namespace vi::tune;

namespace {

// A made-up settings file in the <Name value="x" /> style (no game data).
const std::string kXml =
    "\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n"
    "<Settings>\r\n"
    "  <graphics>\r\n"
    "    <AAType value=\"0\" />\r\n"
    "    <Quality value=\"1\" />\r\n"
    "    <Quality value=\"2\" />\r\n"
    "  </graphics>\r\n"
    "</Settings>\r\n";

const std::filesystem::path kRoot = L"C:/fake/home/Documents/Some Studio/Some Game";

}  // namespace

VI_TEST(learn_diff_finds_changed_xml_attribute) {
  fakes::FakeWorld w;
  w.fs->put(kRoot / "settings.xml", kXml);
  w.fs->put(kRoot / "Profiles" / "p1" / "profile.bin", std::string("\x00\x01\x02", 3));
  w.fs->put(kRoot / "Profiles" / "p1" / "notes.txt", "hello");
  const DirSnapshot before = snapshot_roots(*w.fs, {kRoot});
  VI_CHECK_EQ(before.files.size(), 3u);
  // The owner changes ONE setting in the game and quits: the game rewrites the second Quality element's value.
  std::string after_xml = kXml;
  after_xml.replace(after_xml.find("<Quality value=\"2\""), std::string("<Quality value=\"2\"").size(), "<Quality value=\"3\"");
  w.fs->put(kRoot / "settings.xml", after_xml);
  const DirSnapshot after = snapshot_roots(*w.fs, {kRoot});
  const auto diffs = diff_snapshots(before, after);
  VI_REQUIRE(diffs.size() == 1u);
  VI_CHECK(diffs[0].kind == "changed");
  VI_CHECK(diffs[0].format == "xml_value_attr");
  VI_REQUIRE(diffs[0].xml_changes.size() == 1u);
  const xml::AttrChange& c = diffs[0].xml_changes[0];
  VI_CHECK(c.local_name == "Quality");
  VI_CHECK_EQ(c.occurrence, 2u);
  VI_CHECK(c.attribute == "value");
  VI_CHECK(*c.old_value == "2" && *c.new_value == "3");
  // The proposed overlay: file path relative to the Documents known folder, knob with observed provenance.
  auto ov = overlay_for_knob("gtav_enhanced", "quality", "primary", diffs[0], w.paths());
  VI_REQUIRE(ov.has_value());
  const json::Value* file = &(*ov->find("settings_files")->as_array())[0];
  VI_CHECK(*file->find("path")->as_string() == "{KNOWNFOLDER:Documents}/Some Studio/Some Game/settings.xml");
  VI_CHECK(*file->find("provenance")->as_string() == "observed-on-this-machine");
  const json::Value* knob = ov->find("knobs")->find("quality");
  VI_REQUIRE(knob != nullptr);
  VI_CHECK(*knob->find("locator")->as_string() == "Quality[2]");
  VI_CHECK(knob->find("values")->dump(0) == R"(["2","3"])");
  // Added / removed files are reported, never parsed as knobs.
  w.fs->put(kRoot / "new.cfg", "x=1");
  (void)w.fs->remove(kRoot / "Profiles" / "p1" / "notes.txt");
  const auto d2 = diff_snapshots(after, snapshot_roots(*w.fs, {kRoot}));
  VI_REQUIRE(d2.size() == 2u);
  VI_CHECK(d2[0].kind == "added" || d2[1].kind == "added");
  VI_CHECK(d2[0].kind == "removed" || d2[1].kind == "removed");
  VI_CHECK(!overlay_for_knob("g", "k", "primary", d2[0], w.paths()).has_value());
}

VI_TEST(learn_refuses_more_than_one_change) {
  fakes::FakeWorld w;
  w.fs->put(kRoot / "settings.xml", kXml);
  const DirSnapshot before = snapshot_roots(*w.fs, {kRoot});
  std::string two = kXml;
  two.replace(two.find("<AAType value=\"0\""), std::string("<AAType value=\"0\"").size(), "<AAType value=\"2\"");
  two.replace(two.find("<Quality value=\"1\""), std::string("<Quality value=\"1\"").size(), "<Quality value=\"0\"");
  w.fs->put(kRoot / "settings.xml", two);
  const auto diffs = diff_snapshots(before, snapshot_roots(*w.fs, {kRoot}));
  VI_REQUIRE(diffs.size() == 1u);
  VI_CHECK_EQ(diffs[0].xml_changes.size(), 2u);
  auto ov = overlay_for_knob("g", "k", "primary", diffs[0], w.paths());
  VI_CHECK(!ov.has_value() && ov.error().exit == ExitCode::usage);  // change exactly ONE setting per step
}

VI_TEST(learn_json_settings_diff) {
  fakes::FakeWorld w;
  const std::filesystem::path p = L"C:/fake/data/refrender/settings.json";
  w.fs->put(p, "{\n  \"render_scale\": 1.0,\n  \"nested\": {\"a/b\": 1}\n}\n");
  const DirSnapshot before = snapshot_roots(*w.fs, {p.parent_path()});
  w.fs->put(p, "{\n  \"render_scale\": 1.0,\n  \"nested\": {\"a/b\": 2}\n}\n");
  const auto diffs = diff_snapshots(before, snapshot_roots(*w.fs, {p.parent_path()}));
  VI_REQUIRE(diffs.size() == 1u);
  VI_CHECK(diffs[0].format == "json_pointer");
  VI_REQUIRE(diffs[0].json_changes.size() == 1u);
  VI_CHECK(diffs[0].json_changes[0].pointer == "/nested/a~1b");  // RFC 6901 escaping
  auto ov = overlay_for_knob("refrender", "nested_ab", "extra", diffs[0], w.paths());
  VI_REQUIRE(ov.has_value());
  VI_CHECK(*ov->find("knobs")->find("nested_ab")->find("locator")->as_string() == "/nested/a~1b");
}

VI_TEST(learn_process_observer_and_overlay_merge) {
  const auto data = fakes::test_data_dir() / "observer";
  std::error_code ec;
  std::filesystem::remove_all(data, ec);
  fakes::Rig rig;
  UndoJournal journal(data / "journal");
  Services s = rig.services(journal);
  rig.procctl->extra = {{4, 0, L"System"}, {600, 4, L"explorer.exe"}};
  ProcessObserver obs(s);
  obs.baseline();
  // The owner starts the platform launcher, which starts the game; the game takes the foreground.
  rig.procctl->extra.push_back({700, 600, L"SomeLauncher.exe"});
  rig.procctl->extra.push_back({800, 700, L"SomeGame.exe"});
  rig.procctl->foreground_override = 800u;
  ObserveConfig cfg;
  cfg.seconds = 2;
  cfg.capture = false;
  const auto found = obs.observe(cfg);
  VI_REQUIRE(!found.empty());
  VI_CHECK(found[0].entry.image_name == L"SomeGame.exe");
  VI_CHECK(found[0].came_to_foreground);
  VI_REQUIRE(found[0].launcher_chain.size() == 3u);  // nearest first, up to the root of the Toolhelp parent chain
  VI_CHECK(found[0].launcher_chain[0].image_name == L"SomeLauncher.exe");
  VI_CHECK(found[0].launcher_chain[1].image_name == L"explorer.exe");
  VI_CHECK(found[0].launcher_chain[2].image_name == L"System");
  const json::Value proc_overlay = overlay_for_process("gtav_enhanced", found[0]);
  VI_CHECK(proc_overlay.find("launcher_images")->dump(0) == R"(["SomeLauncher.exe"])");  // shell / system excluded
  // Combine with a learned knob and validate against the shipped skeleton in a fake games directory.
  fakes::FakeFileSystem games;
  const std::filesystem::path gdir = L"C:/fake/games";
  auto shipped = vi::fs::read_file(std::filesystem::path(VI_TUNE_SOURCE_DIR) / "config" / "games" / "gtav_enhanced.json");
  VI_REQUIRE(shipped.has_value());
  games.put(gdir / "gtav_enhanced.json", *shipped);
  fakes::FakeWorld w;
  w.fs->put(kRoot / "settings.xml", kXml);
  const DirSnapshot before = snapshot_roots(*w.fs, {kRoot});
  std::string aa = kXml;
  aa.replace(aa.find("<AAType value=\"0\""), std::string("<AAType value=\"0\"").size(), "<AAType value=\"2\"");
  w.fs->put(kRoot / "settings.xml", aa);
  const auto diffs = diff_snapshots(before, snapshot_roots(*w.fs, {kRoot}));
  VI_REQUIRE(diffs.size() == 1u);
  auto knob = overlay_for_knob("gtav_enhanced", "aa_type", "primary", diffs[0], w.paths());
  VI_REQUIRE(knob.has_value());
  VI_REQUIRE(write_overlay(games, gdir, "gtav_enhanced", proc_overlay).has_value());
  VI_REQUIRE(write_overlay(games, gdir, "gtav_enhanced", *knob).has_value());  // combined with the existing overlay
  VI_CHECK(*games.read(gdir / "gtav_enhanced.json") == *shipped);              // the shipped manifest is untouched
  auto m = load_manifest(games, gdir, "gtav_enhanced");
  VI_REQUIRE(m.has_value());
  VI_CHECK(m->overlay_applied);
  VI_CHECK(m->process_match.image_names == std::vector<std::string>{"SomeGame.exe"});
  VI_CHECK_EQ(m->writable_knob_count(), 1u);  // aa_type confirmed by observation; the other two stay read-only
  VI_CHECK(m->find_knob("aa_type")->provenance == Provenance::ObservedOnThisMachine);
  VI_CHECK(m->find_file("primary")->provenance == Provenance::ObservedOnThisMachine);
  VI_CHECK(m->anti_cheat.kernel);  // not learnable: unchanged
  // Learn mode wrote nothing into the (fake) game folder.
  VI_CHECK(*w.fs->read(kRoot / "settings.xml") == aa);
  // The overlay of another title's id is refused.
  VI_CHECK(!write_overlay(games, gdir, "gtav_enhanced", overlay_for_process("other", found[0])).has_value());
}
