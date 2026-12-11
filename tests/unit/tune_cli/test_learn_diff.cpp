// A scripted learn session on a fake game directory: the owner "starts" the game (a fake process list), picks it,
// changes ONE setting in its XML file and names the knob. vi_tune proposes and, after confirmation, writes
// <id>.local.json with provenance observed-on-this-machine; it never writes into the game directory.
#include "cli_fakes.h"
#include "vi/core/test.h"
#include "vi/tune/manifest.h"
#include "vi/tune/report.h"

using namespace vi;
using namespace vi::tune;
using namespace vi::tune::cli_test;

namespace {

const std::string kXml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n<Settings>\r\n  <graphics>\r\n    <TextureQuality value=\"1\" />\r\n"
    "    <Shadows value=\"2\" />\r\n  </graphics>\r\n</Settings>\r\n";

std::vector<std::filesystem::path> files_under(const std::filesystem::path& root) {
  std::vector<std::filesystem::path> out;
  for (const auto& e : std::filesystem::recursive_directory_iterator(root))
    if (e.is_regular_file()) out.push_back(e.path());
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace

VI_TEST(learn_session_writes_observed_overlay_only) {
  (void)fresh_dir("journal");
  const auto games = fresh_dir("learn_games");
  // The base manifest is the shipped template with an id: everything empty / unverified, the right fields learnable.
  json::Value base = parse_json(read_text(std::filesystem::path(vi::to_wide(VI_TUNE_GAMES_DIR)) / "_template.json"));
  base["id"] = "fakegame";
  base["display_name"] = "Fake Game (learn test)";
  write_text(games / "fakegame.json", tune::dump_canonical(base));

  const auto game_dir = fresh_dir("fake_home") / "Fake Studio" / "Fake Game";
  write_text(game_dir / "settings.xml", kXml);
  write_text(game_dir / "profile.bin", std::string("\x01\x02\x03", 3));
  const auto files_before = files_under(game_dir.parent_path());

  Harness h(games);
  h.procctl->before = {{4, 0, L"System"}, {600, 4, L"explorer.exe"}};
  h.procctl->after = {{700, 600, L"FakeLauncher.exe"}, {800, 700, L"FakeGame.exe"}};
  h.procctl->foreground = 800u;
  ProcessDetails d;
  d.identity.pid = 800;
  d.identity.image_name = L"FakeGame.exe";
  d.file_version = "1.2.3.4";
  h.procctl->detail[800] = d;
  bool owner_changed_setting = false;
  h.console->on_confirm = [&](std::string_view m) {
    if (m.find("start the game") != std::string_view::npos) h.procctl->started = true;
    if (m.find("change exactly ONE setting") != std::string_view::npos && !owner_changed_setting) {
      std::string x = kXml;  // the "game" rewrites its file: TextureQuality 1 -> 2
      x.replace(x.find("TextureQuality value=\"1\""), 24, "TextureQuality value=\"2\"");
      write_text(game_dir / "settings.xml", x);
      owner_changed_setting = true;
    }
    return m.find("Learn another") == std::string_view::npos;  // yes to everything but another round
  };
  h.console->answers = {"1", "texture_quality", ""};  // the game is candidate 1; knob name; role = primary
  const int code = h.run({"learn", "fakegame", "--observe-seconds", "1", "--root", vi::to_utf8(game_dir.wstring())});
  VI_REQUIRE(code == 0);
  VI_CHECK(owner_changed_setting);

  const json::Value ov = parse_json(read_text(games / "fakegame.local.json"));
  const json::Value* pm = ov.find("process_match");
  VI_REQUIRE(pm != nullptr);
  VI_CHECK(pm->find("image_names")->dump(0) == R"(["FakeGame.exe"])");
  VI_CHECK(*pm->find("provenance")->as_string() == "observed-on-this-machine");
  VI_CHECK(ov.find("launcher_images")->dump(0) == R"(["FakeLauncher.exe"])");  // explorer.exe is shell, left out
  const json::Value& file = (*ov.find("settings_files")->as_array())[0];
  VI_CHECK(*file.find("role")->as_string() == "primary");
  VI_CHECK(*file.find("format")->as_string() == "xml_value_attr");
  VI_CHECK(*file.find("provenance")->as_string() == "observed-on-this-machine");
  const json::Value* knob = ov.find("knobs")->find("texture_quality");
  VI_REQUIRE(knob != nullptr);
  VI_CHECK(*knob->find("locator")->as_string() == "TextureQuality");
  VI_CHECK(knob->find("values")->dump(0) == R"(["1","2"])");
  VI_CHECK(*knob->find("provenance")->as_string() == "observed-on-this-machine");

  // The merged manifest loads: the learned knob is writable, the base stays untouched.
  auto fs = real_file_system();
  auto m = load_manifest(*fs, games, "fakegame");
  VI_REQUIRE(m.has_value());
  VI_CHECK(m->overlay_applied);
  VI_CHECK_EQ(m->writable_knob_count(), 1u);
  VI_CHECK(read_text(games / "fakegame.json") == tune::dump_canonical(base));

  // Read-only on the game side: the same files, and only the owner's edit changed them.
  VI_CHECK(files_under(game_dir.parent_path()) == files_before);
  VI_CHECK(read_text(game_dir / "profile.bin") == std::string("\x01\x02\x03", 3));
}

VI_TEST(learn_refuses_titles_without_learnable_fields_and_declined_writes) {
  (void)fresh_dir("journal");
  const auto games = fresh_dir("learn_games2");
  json::Value base = parse_json(read_text(std::filesystem::path(vi::to_wide(VI_TUNE_GAMES_DIR)) / "_template.json"));
  base["id"] = "fixedgame";
  base["learnable"] = json::Value::array();
  write_text(games / "fixedgame.json", tune::dump_canonical(base));
  Harness h(games);
  VI_CHECK_EQ(h.run({"learn", "fixedgame", "--skip-process", "--skip-settings"}), 2);

  base["id"] = "othergame";
  base["learnable"] = parse_json(R"(["process_match", "launcher_images"])");
  write_text(games / "othergame.json", tune::dump_canonical(base));
  h.procctl->after = {{900, 0, L"OtherGame.exe"}};
  h.procctl->foreground = 900u;
  h.console->on_confirm = [&](std::string_view m) {
    if (m.find("start the game") != std::string_view::npos) h.procctl->started = true;
    return m.find("Write") == std::string_view::npos;  // the owner declines the write
  };
  h.console->answers = {"1"};
  VI_CHECK_EQ(h.run({"learn", "othergame", "--observe-seconds", "1", "--skip-settings"}), 0);
  VI_CHECK(!std::filesystem::exists(games / "othergame.local.json"));
  VI_CHECK(h.out.str().find("not written") != std::string::npos);
}
