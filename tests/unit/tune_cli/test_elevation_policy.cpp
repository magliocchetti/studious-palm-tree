// Elevation policy: with a fake elevated token (or an elevation probe that fails: unknown counts as elevated) every
// direct or uri launch exits 7 before anything starts, including the title's own schema command (knobs_from); a manual
// launch stays allowed. Unelevated, the same manifest plans normally. In-process with fakes: nothing is launched.
#include "cli_fakes.h"
#include "vi/core/test.h"
#include "vi/tune/report.h"

using namespace vi;
using namespace vi::tune;
using namespace vi::tune::cli_test;

namespace {

// A made-up title with every launch kind and knobs from its schema command.
std::filesystem::path make_games() {
  const auto games = fresh_dir("elev_games");
  const std::string manifest = R"({
  "schema": 1, "id": "elevgame", "display_name": "elevation policy test title", "d3d_api": "d3d12",
  "process_match": {"image_names": ["elevgame.exe"], "provenance": "in-tree", "source": "test fixture", "fallback": "launched_process"},
  "anti_cheat": {"vendor": "none", "kernel": false, "max_tier": "T3", "provenance": "in-tree", "source": "test fixture"},
  "settings_files": [{"role": "primary", "format": "json_pointer", "path": "{DATA_DIR}/elevgame/settings.json",
                      "provenance": "in-tree", "source": "test fixture"}],
  "knobs": {},
  "knobs_from": {"kind": "cli_schema", "args": ["--dump-settings-schema"], "launch_mode": "direct", "file": "primary"},
  "launch_modes": {
    "direct": {"kind": "direct", "default": true, "exe": "{BIN_DIR}/elevgame.exe", "args": ["--bench-frames", "{frames}"]},
    "uri": {"kind": "uri", "uri": "elevgame-store://run/1"},
    "manual": {"kind": "manual", "note": "test"}
  },
  "benchmark": {"kind": "cli", "measure_unit": "frames", "null_workload": null, "timeout_s": 60},
  "capture": {"preferred": "inproc", "fallback": "none"}
}
)";
  write_text(games / "elevgame.json", manifest);
  return games;
}

const std::string kSchema =
    R"({"schema_version": 1, "keys": [{"name": "quality", "type": "enum", "enum": ["low", "high"], "default": "low"}]})";

}  // namespace

VI_TEST(elevated_token_refuses_direct_and_uri_launches) {
  (void)fresh_dir("journal");
  Harness h(make_games());
  h.launcher->schema = kSchema;
  h.elevation->elevated = true;

  VI_CHECK_EQ(h.run({"run", "elevgame"}), 7);
  VI_CHECK(h.err.str().find("elevated") != std::string::npos);
  VI_CHECK_EQ(h.run({"run", "elevgame", "--launch-mode", "direct", "--set", "quality=high"}), 7);
  VI_CHECK_EQ(h.run({"run", "elevgame", "--launch-mode", "uri"}), 7);
  VI_CHECK_EQ(h.run({"sweep", "elevgame", "--plan", "ofat", "--knob", "quality=low,high"}), 7);
  VI_CHECK_EQ(h.run({"sweep", "elevgame", "--launch-mode", "uri", "--plan", "ofat", "--knob", "quality=low,high"}), 7);

  h.elevation->elevated = false;
  h.elevation->fail = true;  // unknown elevation fails closed
  VI_CHECK_EQ(h.run({"run", "elevgame"}), 7);
  VI_CHECK_EQ(h.run({"sweep", "elevgame", "--launch-mode", "uri", "--knob", "quality=low,high"}), 7);

  // Nothing was started: no launch, no platform URI, no schema command, no process wait.
  VI_CHECK_EQ(h.launcher->direct, 0);
  VI_CHECK_EQ(h.launcher->uri, 0);
  VI_CHECK_EQ(h.launcher->schema_runs, 0);
  VI_CHECK_EQ(h.launcher->waits, 0);

  // A plan never launches; elevated, the schema command is skipped and its knobs are unknown (usage).
  VI_CHECK_EQ(h.run({"plan", "elevgame", "--json"}), 0);
  VI_CHECK(parse_json(h.out.str()).find("launch")->find("refused")->as_string()->find("elevated") != std::string::npos);
  VI_CHECK_EQ(h.run({"plan", "elevgame", "--set", "quality=high"}), 2);
  VI_CHECK_EQ(h.launcher->schema_runs, 0);
}

VI_TEST(elevated_token_still_allows_a_manual_launch) {
  (void)fresh_dir("journal");
  Harness h(make_games());
  h.launcher->schema = kSchema;
  h.elevation->elevated = true;
  bool asked = false;
  h.console->on_confirm = [&](std::string_view m) {
    if (m.find("platform launcher") != std::string_view::npos) asked = true;
    return false;  // the owner cancels: the run ends before anything is measured
  };
  const int code = h.run({"run", "elevgame", "--launch-mode", "manual"});
  VI_CHECK(code != 7);
  VI_CHECK(asked);
  VI_CHECK_EQ(h.launcher->direct + h.launcher->uri + h.launcher->schema_runs, 0);
  UndoJournal j(data_dir() / "journal");
  VI_CHECK(!j.has_pending());  // the cancelled run restored everything it had journaled
}

VI_TEST(unelevated_plan_uses_the_schema_and_allows_direct_launch) {
  (void)fresh_dir("journal");
  Harness h(make_games());
  h.launcher->schema = kSchema;
  VI_CHECK_EQ(h.run({"plan", "elevgame", "--set", "quality=high", "--json"}), 0);
  VI_CHECK_EQ(h.launcher->schema_runs, 1);
  const json::Value d = parse_json(h.out.str());
  VI_CHECK(*d.find("launch")->find("kind")->as_string() == "direct");
  VI_CHECK_EQ(h.launcher->direct, 0);  // planning launches nothing
}
