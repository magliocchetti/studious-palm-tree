// Settings transaction: journal before change, crash recovery (TerminateProcess in a child), live-target refusal,
// post-run drift. Real files only inside the test's build-tree data directory (VI_DATA_DIR); fake files
// otherwise.
#include <cstdio>
#include <filesystem>
#include <string>

#include "tune_fakes.h"
#include "vi/core/fs.h"
#include "vi/core/sha256.h"
#include "vi/core/test.h"
#include "vi/core/undo_journal.h"
#include "vi/core/win.h"
#include "vi/tune/adapter.h"
#include "vi/tune/gates.h"
#include "vi/tune/settings_txn.h"

using namespace vi;
using namespace vi::tune;

namespace {

GameManifest json_manifest(const std::filesystem::path& settings) {
  GameManifest m;
  m.id = "txn";
  m.display_name = "txn test";
  m.process_match.image_names = {"txn_game.exe"};
  m.launcher_images = {"txn_launcher.exe"};
  SettingsFile f;
  f.role = "primary";
  f.format = SettingsFormat::JsonPointer;
  f.path = vi::to_utf8(settings.generic_wstring());
  f.provenance = Provenance::InTree;
  m.settings_files.push_back(f);
  Knob k;
  k.name = "render_scale";
  k.file = "primary";
  k.locator = "/render_scale";
  k.type = KnobType::Number;
  k.range = std::make_pair(0.25, 1.0);
  k.provenance = Provenance::InTree;
  m.knobs.push_back(k);
  return m;
}

std::filesystem::path fresh_dir(const char* name) {
  const auto d = fakes::test_data_dir() / name;
  std::error_code ec;
  std::filesystem::remove_all(d, ec);
  std::filesystem::create_directories(d, ec);
  return d;
}

const std::string kOriginal = "{\n  \"render_scale\": 1.0,\n  \"vsync\": 1\n}\n";

// Runs the crash child; returns its exit code.
DWORD run_child(const std::filesystem::path& journal_dir, const std::filesystem::path& settings,
                const std::filesystem::path& backups, const wchar_t* stage) {
  const std::filesystem::path exe = VI_TUNE_CRASH_CHILD;
  std::wstring cmd = quote_arg(exe.wstring()) + L" " + quote_arg(journal_dir.wstring()) + L" " +
                     quote_arg(settings.wstring()) + L" " + quote_arg(backups.wstring()) + L" " + stage;
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    throw std::runtime_error("cannot start the crash child: " + vi::win32_error_string(GetLastError()));
  vi::UniqueHandle proc(pi.hProcess), thread(pi.hThread);
  WaitForSingleObject(proc.get(), 60000);
  DWORD code = 1;
  GetExitCodeProcess(proc.get(), &code);
  return code;
}

std::string file_sha(const std::filesystem::path& p) {
  auto h = vi::sha256_file(p);
  return h ? *h : std::string();
}

void crash_and_recover(const char* name, const wchar_t* stage, bool expect_written, DWORD expect_code = 77) {
  const auto dir = fresh_dir(name);
  const auto settings = dir / "settings.json";
  const auto journal_dir = dir / "journal";
  const auto backups = dir / "backups";
  VI_REQUIRE(vi::fs::atomic_write(settings, kOriginal).has_value());
  const std::string original_sha = vi::sha256_hex(kOriginal);
  const DWORD code = run_child(journal_dir, settings, backups, stage);
  VI_CHECK_EQ(code, expect_code);  // TerminateProcess: no destructor, no atexit handler, no restore
  if (expect_written) VI_CHECK(file_sha(settings) != original_sha);
  else VI_CHECK(file_sha(settings) == original_sha);
  // Recovery (what `vi_tune recover` does): open the journal, register the restorers, restore everything.
  UndoJournal journal(journal_dir);
  VI_CHECK(journal.has_pending());
  register_settings_file_restorer(journal, real_file_system());
  const auto results = journal.restore_all();
  VI_REQUIRE(results.size() == 1u);
  if (!results[0].ok) std::printf("    restore_all: %s\n", results[0].message.c_str());
  VI_CHECK(results[0].ok);
  VI_CHECK(!journal.has_pending());
  VI_CHECK(file_sha(settings) == original_sha);
  // A second recovery is a no-op.
  VI_CHECK(journal.restore_all().empty());
}

}  // namespace

VI_TEST(txn_crash_between_record_and_write_restores_original) {
  crash_and_recover("crash_recorded", L"recorded", false);
  crash_and_recover("crash_backed_up", L"backed_up", false);
}

VI_TEST(txn_crash_after_write_restores_original) {
  crash_and_recover("crash_written", L"written", true);
  crash_and_recover("crash_none", L"none", true, 0);  // finished apply, died before restore
}

VI_TEST(txn_apply_restore_real_files) {
  const auto dir = fresh_dir("apply_restore");
  const auto settings = dir / "settings.json";
  VI_REQUIRE(vi::fs::atomic_write(settings, kOriginal).has_value());
  UndoJournal journal(dir / "journal");
  auto fs = real_file_system();
  const GameManifest m = json_manifest(settings);
  PathContext ctx;
  auto plan = plan_settings(m, {{"render_scale", json::Value(0.5)}}, *fs, ctx);
  VI_REQUIRE(plan.has_value());
  VI_CHECK_EQ(plan->writes(), 1u);
  VI_CHECK(plan->describe().find("render_scale (/render_scale): 1.0 -> 0.5") != std::string::npos);
  {
    SettingsTxn txn(journal, fs, dir / "backups");
    const auto applied = txn.apply(*plan, {});
    if (!applied) std::printf("    apply: %s\n", to_string(applied.error()).c_str());
    VI_REQUIRE(applied.has_value());
    VI_CHECK(journal.has_pending());
    auto now = vi::fs::read_file(settings);
    VI_REQUIRE(now.has_value());
    VI_CHECK(now->find("\"render_scale\": 0.5") != std::string::npos);
    VI_CHECK(txn.check_drift().empty());
    const auto restored = txn.restore();
    if (!restored) std::printf("    restore: %s\n", to_string(restored.error()).c_str());
    VI_REQUIRE(restored.has_value());
  }
  VI_CHECK(!journal.has_pending());
  VI_CHECK(file_sha(settings) == vi::sha256_hex(kOriginal));
  // A file that did not exist is created by the write and removed again by the restore.
  const auto absent = dir / "absent.json";
  auto plan2 = plan_settings(json_manifest(absent), {{"render_scale", json::Value(0.75)}}, *fs, ctx);
  VI_REQUIRE(plan2.has_value());
  {
    SettingsTxn txn(journal, fs, dir / "backups");
    VI_REQUIRE(txn.apply(*plan2, {}).has_value());
    VI_CHECK(std::filesystem::exists(absent));
  }  // destructor restores
  VI_CHECK(!std::filesystem::exists(absent));
  VI_CHECK(!journal.has_pending());
}

VI_TEST(txn_live_target_refuses) {
  fakes::FakeFileSystem fs;
  fs.put(L"C:/fake/settings.json", kOriginal);
  auto sfs = std::make_shared<fakes::FakeFileSystem>(fs);
  const GameManifest m = json_manifest(L"C:/fake/settings.json");
  auto plan = plan_settings(m, {{"render_scale", json::Value(0.5)}}, *sfs, PathContext{});
  VI_REQUIRE(plan.has_value());
  const auto dir = fresh_dir("live_target");
  UndoJournal journal(dir / "journal");
  // The game (or its launcher) is running: refuse with exit game_running, nothing journaled, nothing written.
  const std::vector<ProcessEntry> snap = {{100, 4, L"explorer.exe"}, {200, 100, L"TXN_LAUNCHER.EXE"}};
  const auto running = matching_processes(m, snap);
  VI_REQUIRE(running.size() == 1u);
  SettingsTxn txn(journal, sfs, L"C:/fake/backups");
  const uint64_t writes_before = sfs->writes;
  auto r = txn.apply(*plan, running);
  VI_CHECK(!r.has_value() && r.error().exit == ExitCode::game_running);
  VI_CHECK(!journal.has_pending());
  VI_CHECK_EQ(sfs->writes, writes_before);
  VI_CHECK(*sfs->read(L"C:/fake/settings.json") == kOriginal);
  // The ManifestAdapter checks the live process list itself.
  fakes::Rig rig;
  rig.world.fs->put(L"C:/fake/settings.json", kOriginal);
  rig.procctl->extra = {{300, 4, L"txn_game.exe"}};
  Services s = rig.services(journal);
  ManifestAdapter adapter(s, m);
  auto p2 = adapter.plan({{"render_scale", json::Value(0.5)}});
  VI_REQUIRE(p2.has_value());
  auto a2 = adapter.apply(*p2);
  VI_CHECK(!a2.has_value() && a2.error().exit == ExitCode::game_running);
  // The file changed since the plan was made: refuse.
  rig.procctl->extra.clear();
  rig.world.fs->put(L"C:/fake/settings.json", "{\"render_scale\": 0.25}");
  auto a3 = adapter.apply(*p2);
  VI_CHECK(!a3.has_value());
  VI_CHECK(!journal.has_pending());
}

VI_TEST(txn_post_run_drift_makes_run_invalid) {
  auto fs = std::make_shared<fakes::FakeFileSystem>();
  fs->put(L"C:/fake/settings.json", kOriginal);
  const GameManifest m = json_manifest(L"C:/fake/settings.json");
  auto plan = plan_settings(m, {{"render_scale", json::Value(0.5)}}, *fs, PathContext{});
  VI_REQUIRE(plan.has_value());
  const auto dir = fresh_dir("drift");
  UndoJournal journal(dir / "journal");
  SettingsTxn txn(journal, fs, L"C:/fake/backups");
  VI_REQUIRE(txn.apply(*plan, {}).has_value());
  VI_CHECK(txn.check_drift().empty());
  // The "game" clamps the value on exit.
  fs->put(L"C:/fake/settings.json", "{\n  \"render_scale\": 1.0,\n  \"vsync\": 1\n}\n");
  const auto drift = txn.check_drift();
  VI_REQUIRE(drift.size() == 1u);
  VI_CHECK(drift[0].role == "primary");
  VI_CHECK(drift[0].file_name == "settings.json");
  GateInput gi;
  gi.drift = drift;
  gi.app_frames = 5000;
  gi.focus = {{0, true}};
  const GateResult g = evaluate_gates(gi);
  VI_CHECK(!g.valid);
  VI_CHECK(g.has_failure("settings_drift"));
  VI_REQUIRE(txn.restore().has_value());
  VI_CHECK(*fs->read(L"C:/fake/settings.json") == kOriginal);
}

VI_TEST(txn_xml_and_snapshot_files) {
  auto fs = std::make_shared<fakes::FakeFileSystem>();
  const std::string xml = "\xEF\xBB\xBF<Settings>\r\n  <Quality value=\"2\" />\r\n</Settings>\r\n";
  fs->put(L"C:/docs/Game/settings.xml", xml);
  fs->put(L"C:/docs/Game/profile.bin", std::string("\x01\x02\x03", 3));
  fs->onedrive_root = L"c:/docs";
  GameManifest m;
  m.id = "xmlgame";
  m.settings_files = {{"primary", SettingsFormat::XmlValueAttr, "{KNOWNFOLDER:Documents}/Game/settings.xml", Provenance::ObservedOnThisMachine, ""},
                      {"profile", SettingsFormat::Binary, "{KNOWNFOLDER:Documents}/Game/profile.bin", Provenance::ObservedOnThisMachine, ""}};
  Knob k;
  k.name = "quality";
  k.file = "primary";
  k.locator = "Quality";
  k.type = KnobType::Enum;
  k.values = {json::Value("1"), json::Value("2"), json::Value("3")};
  k.provenance = Provenance::ObservedOnThisMachine;
  m.knobs.push_back(k);
  PathContext ctx;
  ctx.documents = std::filesystem::path(L"C:/docs");
  auto plan = plan_settings(m, {{"quality", json::Value("3")}}, *fs, ctx);
  VI_REQUIRE(plan.has_value());
  VI_REQUIRE(plan->files.size() == 2u);
  VI_CHECK(plan->files[0].write && !plan->files[1].write);  // binary: snapshot only
  VI_CHECK(plan->files[0].after == "\xEF\xBB\xBF<Settings>\r\n  <Quality value=\"3\" />\r\n</Settings>\r\n");
  VI_CHECK_EQ(plan->warnings.size(), 2u);  // both files under the (fake) OneDrive root
  const auto readings = read_knobs(m, *fs, ctx);
  VI_REQUIRE(readings.size() == 1u);
  VI_CHECK(*readings[0].value.as_string() == "2");
  const auto dir = fresh_dir("xml");
  UndoJournal journal(dir / "journal");
  {
    SettingsTxn txn(journal, fs, L"C:/fake/backups");
    VI_REQUIRE(txn.apply(*plan, {}).has_value());
    // The game rewrote its binary profile during the run: restore puts the snapshot back.
    fs->put(L"C:/docs/Game/profile.bin", "changed");
    VI_CHECK(txn.check_drift().empty());  // drift is checked on written files only
    VI_REQUIRE(txn.restore().has_value());
  }
  VI_CHECK(*fs->read(L"C:/docs/Game/settings.xml") == xml);
  VI_CHECK(*fs->read(L"C:/docs/Game/profile.bin") == std::string("\x01\x02\x03", 3));
  VI_CHECK(!journal.has_pending());
  // A failed write rolls everything back and leaves nothing pending.
  fs->fail_write = [](const std::filesystem::path& p) { return p.filename() == L"settings.xml"; };
  {
    SettingsTxn txn(journal, fs, L"C:/fake/backups");
    auto r = txn.apply(*plan, {});
    VI_CHECK(!r.has_value());
  }
  VI_CHECK(!journal.has_pending());
  VI_CHECK(*fs->read(L"C:/docs/Game/settings.xml") == xml);
}
