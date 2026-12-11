// A scripted learn session on a fake game directory: the owner "starts" the game (a fake process list), picks it,
// changes ONE setting in its XML file and names the knob. vi_tune proposes and, after confirmation, writes
// <id>.local.json with provenance observed-on-this-machine; it never writes into the game directory. Roles: each
// settings file keeps one role across the session and the manifest.
#include <algorithm>
#include <functional>
#include <stdexcept>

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

namespace {

const std::string kVideoXml =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n<Video>\r\n  <VSync value=\"0\" />\r\n</Video>\r\n";

void replace_in(const std::filesystem::path& file, const std::string& from, const std::string& to) {
  std::string s = read_text(file);
  const size_t at = s.find(from);
  if (at == std::string::npos) throw std::runtime_error("test edit: '" + from + "' not found");
  write_text(file, s.replace(at, from.size(), to));
}

// A learn session over `root` (--skip-process) in which the owner's i-th "change ONE setting" is edits[i]; every step
// is followed by another one until the edits run out, then the proposal is written.
int learn_steps(Harness& h, const std::string& game, const std::filesystem::path& root,
                std::vector<std::function<void()>> edits) {
  size_t step = 0;
  h.console->on_confirm = [&, edits](std::string_view m) {
    if (m.find("change exactly ONE setting") != std::string_view::npos && step < edits.size()) edits[step++]();
    if (m.find("Learn another") != std::string_view::npos) return step < edits.size();
    return true;
  };
  return h.run({"learn", game, "--skip-process", "--root", vi::to_utf8(root.wstring())});
}

const json::Value* settings_file(const json::Value& overlay, const std::string& role) {
  for (const json::Value& f : *overlay.find("settings_files")->as_array())
    if (*f.find("role")->as_string() == role) return &f;
  return nullptr;
}

std::string generic(const std::filesystem::path& p) { return vi::to_utf8(p.generic_wstring()); }

}  // namespace

// A role names one settings file. A second file may not take the role of the first (it would move the first file's
// knobs into it): the role is refused and asked again. A later knob in a file the session already knows goes into that
// file's role without a question.
VI_TEST(learn_gives_each_settings_file_its_own_role) {
  (void)fresh_dir("journal");
  const auto games = fresh_dir("learn_games3");
  json::Value base = parse_json(read_text(std::filesystem::path(vi::to_wide(VI_TUNE_GAMES_DIR)) / "_template.json"));
  base["id"] = "twofiles";
  write_text(games / "twofiles.json", tune::dump_canonical(base));
  const auto root = fresh_dir("two_files_home") / "Two Files";
  const auto settings = root / "settings.xml";
  const auto video = root / "video.xml";
  write_text(settings, kXml);
  write_text(video, kVideoXml);

  Harness h(games);
  h.console->answers = {"texture_quality", "",              // step 1: settings.xml becomes "primary"
                        "vsync", "primary", "video",       // step 2: "primary" is refused for video.xml, then "video"
                        "shadows"};                        // step 3: settings.xml again: no role question
  auto texture = [&] { replace_in(settings, "TextureQuality value=\"1\"", "TextureQuality value=\"2\""); };
  const int code = learn_steps(h, "twofiles", root,
                               {texture, [&] { replace_in(video, "VSync value=\"0\"", "VSync value=\"1\""); },
                                [&] { replace_in(settings, "Shadows value=\"2\"", "Shadows value=\"3\""); }});
  VI_REQUIRE(code == 0);
  VI_CHECK(h.console->answers.empty());  // every answer was asked for, none more
  VI_CHECK(h.err.str().find("role 'primary' already names settings.xml") != std::string::npos);
  VI_CHECK(std::any_of(h.console->transcript.begin(), h.console->transcript.end(), [](const std::string& t) {
    return t.find("this file is settings file 'primary' already") != std::string::npos;
  }));

  const json::Value ov = parse_json(read_text(games / "twofiles.local.json"));
  VI_CHECK_EQ(ov.find("settings_files")->as_array()->size(), 2u);
  VI_REQUIRE(settings_file(ov, "primary") != nullptr && settings_file(ov, "video") != nullptr);
  VI_CHECK(*settings_file(ov, "primary")->find("path")->as_string() == generic(settings));
  VI_CHECK(*settings_file(ov, "video")->find("path")->as_string() == generic(video));
  const json::Value* knobs = ov.find("knobs");
  VI_CHECK(*knobs->find("texture_quality")->find("file")->as_string() == "primary");
  VI_CHECK(*knobs->find("vsync")->find("file")->as_string() == "video");
  VI_CHECK(*knobs->find("shadows")->find("file")->as_string() == "primary");
  VI_CHECK(knobs->find("shadows")->find("values")->dump(0) == R"(["2","3"])");

  auto fs = real_file_system();
  auto m = load_manifest(*fs, games, "twofiles");
  VI_REQUIRE(m.has_value());
  VI_CHECK_EQ(m->writable_knob_count(), 3u);
}

// The manifest's own settings files count too: a file the manifest already names (here through a {DATA_DIR} template)
// keeps its role, and another file cannot take that role; an empty answer then skips the step.
VI_TEST(learn_keeps_a_manifest_role_on_its_own_file) {
  (void)fresh_dir("journal");
  const auto games = fresh_dir("learn_games4");
  const auto root = fresh_dir("lead_home") / "Lead Game";
  const auto settings = root / "settings.xml";
  const auto video = root / "video.xml";
  write_text(settings, kXml);
  write_text(video, kVideoXml);
  json::Value base = parse_json(read_text(std::filesystem::path(vi::to_wide(VI_TUNE_GAMES_DIR)) / "_template.json"));
  base["id"] = "leadgame";
  json::Value lead = json::Value::object();
  lead["role"] = "primary";
  lead["format"] = "xml_value_attr";
  lead["path"] = "{DATA_DIR}/lead_home/Lead Game/settings.xml";
  lead["provenance"] = "unverified";
  lead["source"] = "test lead";
  base["settings_files"].push(std::move(lead));
  write_text(games / "leadgame.json", tune::dump_canonical(base));

  Harness h(games);
  h.console->answers = {"vsync", "",                // step 1: video.xml; "primary" names settings.xml: Enter skips
                        "texture_quality",          // step 2: settings.xml is the manifest's "primary": no question
                        "vsync", "second"};         // step 3: video.xml again, under a new role
  auto texture = [&] { replace_in(settings, "TextureQuality value=\"1\"", "TextureQuality value=\"2\""); };
  const int code = learn_steps(h, "leadgame", root,
                               {[&] { replace_in(video, "VSync value=\"0\"", "VSync value=\"1\""); }, texture,
                                [&] { replace_in(video, "VSync value=\"1\"", "VSync value=\"2\""); }});
  VI_REQUIRE(code == 0);
  VI_CHECK(h.console->answers.empty());
  VI_CHECK(h.err.str().find("no settings file role given: step skipped") != std::string::npos);
  VI_CHECK(std::any_of(h.console->transcript.begin(), h.console->transcript.end(), [](const std::string& t) {
    return t.find("roles of other files: primary; empty = skip this step") != std::string::npos;
  }));

  const json::Value ov = parse_json(read_text(games / "leadgame.local.json"));
  VI_CHECK_EQ(ov.find("settings_files")->as_array()->size(), 2u);
  VI_REQUIRE(settings_file(ov, "primary") != nullptr && settings_file(ov, "second") != nullptr);
  VI_CHECK(*settings_file(ov, "primary")->find("path")->as_string() == generic(settings));
  VI_CHECK(*settings_file(ov, "second")->find("path")->as_string() == generic(video));
  VI_CHECK(*ov.find("knobs")->find("texture_quality")->find("file")->as_string() == "primary");
  VI_CHECK(*ov.find("knobs")->find("vsync")->find("file")->as_string() == "second");
  VI_CHECK(ov.find("knobs")->find("vsync")->find("values")->dump(0) == R"(["1","2"])");

  auto fs = real_file_system();
  auto m = load_manifest(*fs, games, "leadgame");
  VI_REQUIRE(m.has_value());
  VI_CHECK(m->find_file("primary")->provenance == Provenance::ObservedOnThisMachine);  // the lead, now observed
  VI_CHECK_EQ(m->settings_files.size(), 2u);
  VI_CHECK_EQ(m->writable_knob_count(), 2u);
}
