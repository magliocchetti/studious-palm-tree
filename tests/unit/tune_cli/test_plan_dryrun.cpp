// vi_tune plan on the shipped refrender manifest (its knobs come from `refrender --dump-settings-schema`, run without a
// window): --set render_scale=0.5 shows exactly one changed value and nothing is written; a sweep plan prints the
// achievable minimum p and picks enough paired blocks for Holm to be able to reach alpha.
#include "cli_test_util.h"
#include "vi/core/test.h"

using namespace vi;
using namespace vi::tune::cli_test;

namespace {

const std::string kSettings = "{\n  \"schema_version\": 1,\n  \"render_scale\": 1.0\n}\n";

std::filesystem::path setup() {
  if (!std::filesystem::exists(std::filesystem::path(VI_TUNE_EXE).parent_path() / L"refrender.exe"))
    VI_SKIP("refrender.exe is not built (VI_BUILD_REFRENDER=OFF)");
  (void)fresh_dir("journal");
  const auto settings = fresh_dir("refrender") / "settings.json";
  write_text(settings, kSettings);
  return settings;
}

std::vector<std::string> with_games(std::vector<std::string> args) {
  args.insert(args.begin(), {"--games-dir", VI_TUNE_GAMES_DIR});
  return args;
}

}  // namespace

VI_TEST(plan_dry_run_shows_one_change_and_writes_nothing) {
  const auto settings = setup();
  const std::string sha_before = file_sha256(settings);
  const Result r = run_vi_tune(with_games({"plan", "refrender", "--set", "render_scale=0.5", "--dry-run", "--json"}));
  VI_REQUIRE(r.exit_code == 0);
  const json::Value d = parse_json(r.out);
  VI_CHECK(d.find("applies_nothing")->as_bool() == std::optional<bool>(true));
  size_t changes = 0, written = 0;
  for (const json::Value& f : *d.find("settings")->find("files")->as_array()) {
    if (f.find("write")->as_bool() == std::optional<bool>(true)) ++written;
    for (const json::Value& c : *f.find("changes")->as_array()) {
      ++changes;
      VI_CHECK(*c.find("knob")->as_string() == "render_scale");
      VI_CHECK(c.find("old")->as_double() == std::optional<double>(1.0));
      VI_CHECK(c.find("new")->as_double() == std::optional<double>(0.5));
    }
    VI_CHECK(*f.find("before_sha256")->as_string() == sha_before);
  }
  VI_CHECK_EQ(changes, 1u);
  VI_CHECK_EQ(written, 1u);
  VI_CHECK(d.find("sweep")->is_null());
  VI_CHECK(file_sha256(settings) == sha_before);  // nothing applied
  VI_CHECK(!std::filesystem::exists(data_dir() / "tune" / "backups"));

  // The text form shows the byte diff of the one changed line.
  const Result t = run_vi_tune(with_games({"plan", "refrender", "--set", "render_scale=0.5", "--dry-run"}));
  VI_REQUIRE(t.exit_code == 0);
  VI_CHECK(t.out.find("-  \"render_scale\": 1.0") != std::string::npos);
  VI_CHECK(t.out.find("+  \"render_scale\": 0.5") != std::string::npos);
  VI_CHECK(file_sha256(settings) == sha_before);

  // plan is always a dry run: without --dry-run it prints the same and still writes nothing, and the help says so.
  const Result plain = run_vi_tune(with_games({"plan", "refrender", "--set", "render_scale=0.5"}));
  VI_REQUIRE(plain.exit_code == 0);
  VI_CHECK(plain.out == t.out);
  VI_CHECK(file_sha256(settings) == sha_before);
  const Result help = run_vi_tune({"--help"});
  VI_CHECK_EQ(help.exit_code, 0);
  VI_CHECK(help.out.find("plan is always a dry run: --dry-run is accepted and changes nothing") != std::string::npos);
}

VI_TEST(plan_rejects_bad_requests) {
  (void)setup();
  VI_CHECK_EQ(run_vi_tune(with_games({"plan", "refrender", "--set", "render_scale=7"})).exit_code, 2);   // out of range
  VI_CHECK_EQ(run_vi_tune(with_games({"plan", "refrender", "--set", "no_such_knob=1"})).exit_code, 2);
  VI_CHECK_EQ(run_vi_tune(with_games({"plan", "refrender", "--knob", "render_scale=0.5,1.0", "--reps", "25"})).exit_code, 2);
  VI_CHECK_EQ(run_vi_tune(with_games({"plan", "refrender", "--knob", "render_scale=0.5,1.0", "--reps", "0"})).exit_code, 2);
  VI_CHECK_EQ(run_vi_tune(with_games({"plan", "no_such_game"})).exit_code, 4);
}

VI_TEST(plan_prints_power_and_default_blocks) {
  (void)setup();
  // render_scale baseline 1.0 (the file) -> 1 candidate; shading_iterations baseline 32 (default) -> 2 candidates.
  const std::vector<std::string> sweep = {"plan", "refrender", "--knob", "render_scale=0.5,1.0", "--knob",
                                          "shading_iterations=8,64", "--plan", "ofat", "--budget-min", "10000", "--json"};
  const Result r = run_vi_tune(with_games(sweep));
  VI_REQUIRE(r.exit_code == 0);
  const json::Value doc = parse_json(r.out);
  const json::Value* pw = doc.find("sweep")->find("power");
  VI_REQUIRE(pw != nullptr);
  VI_CHECK(pw->find("candidates")->as_uint64() == std::optional<uint64_t>(3));
  VI_CHECK(pw->find("required_blocks")->as_uint64() == std::optional<uint64_t>(7));  // 3 * 2/2^7 = 0.047 <= 0.05
  VI_CHECK(pw->find("blocks")->as_uint64() == std::optional<uint64_t>(7));
  VI_CHECK(pw->find("min_sign_flip_p")->as_double() == std::optional<double>(2.0 / 128.0));
  VI_CHECK(*pw->find("status")->as_string() == "ok");
  VI_CHECK(pw->find("reps_explicit")->as_bool() == std::optional<bool>(false));

  std::vector<std::string> six = sweep;
  six.insert(six.end(), {"--reps", "6"});
  const Result s = run_vi_tune(with_games(six));
  VI_REQUIRE(s.exit_code == 0);
  const json::Value doc6 = parse_json(s.out);
  const json::Value* pw6 = doc6.find("sweep")->find("power");
  VI_CHECK(*pw6->find("status")->as_string() == "insufficient power");  // 3 * 2/2^6 = 0.094 > 0.05
  VI_CHECK(s.err.find("INSUFFICIENT POWER") != std::string::npos);

  // Text form: the achievable minimum p is printed.
  std::vector<std::string> text(sweep.begin(), sweep.end() - 1);
  const Result t = run_vi_tune(with_games(text));
  VI_REQUIRE(t.exit_code == 0);
  VI_CHECK(t.out.find("smallest sign-flip p = 2/2^7") != std::string::npos);
  VI_CHECK(t.out.find("smallest Holm-adjusted p") != std::string::npos);

  // One candidate: the design minimum of 6 blocks already reaches alpha (2/64).
  const Result one = run_vi_tune(with_games({"plan", "refrender", "--knob", "render_scale=0.5,1.0", "--json"}));
  VI_REQUIRE(one.exit_code == 0);
  VI_CHECK(parse_json(one.out).find("sweep")->find("power")->find("blocks")->as_uint64() == std::optional<uint64_t>(6));

  // A budget that fits the explicit 2 blocks (1 null + 2 x 2 runs = 5 min) but not 6 (13 min) still counts the candidate.
  const Result tight = run_vi_tune(with_games({"plan", "refrender", "--knob", "render_scale=0.5,1.0", "--reps", "2",
                                               "--minutes-per-run", "1", "--budget-min", "10", "--json"}));
  VI_REQUIRE(tight.exit_code == 0);
  const json::Value tight_doc = parse_json(tight.out);
  const json::Value* pwt = tight_doc.find("sweep")->find("power");
  VI_CHECK(pwt->find("candidates")->as_uint64() == std::optional<uint64_t>(1));
  VI_CHECK(*pwt->find("status")->as_string() == "insufficient power");
  VI_CHECK(tight.err.find("INSUFFICIENT POWER") != std::string::npos);
}

VI_TEST(plan_latency_limit_applies_to_latency_knobs) {
  (void)setup();
  const Result lat = run_vi_tune(with_games({"plan", "refrender", "--knob", "max_frame_latency=1,2", "--json"}));
  VI_REQUIRE(lat.exit_code == 0);
  const json::Value lat_doc = parse_json(lat.out);
  const json::Value* sw = lat_doc.find("sweep");
  const auto limit = sw->find("latency_limit_ms")->as_double();
  VI_REQUIRE(limit.has_value());
  VI_CHECK(*limit > 0 && *limit <= 4000.0 / 24.0);  // four refresh periods of a >= 24 Hz display
  VI_CHECK(sw->find("latency_limit_source")->as_string()->starts_with("default"));
  const Result expl = run_vi_tune(with_games({"plan", "refrender", "--knob", "max_frame_latency=1,2", "--latency-limit-ms", "50", "--json"}));
  VI_REQUIRE(expl.exit_code == 0);
  VI_CHECK(parse_json(expl.out).find("sweep")->find("latency_limit_ms")->as_double() == std::optional<double>(50.0));
  const Result none = run_vi_tune(with_games({"plan", "refrender", "--knob", "render_scale=0.5,1.0", "--json"}));
  VI_REQUIRE(none.exit_code == 0);
  VI_CHECK(parse_json(none.out).find("sweep")->find("latency_limit_ms")->is_null());
  // The constraint belongs to the smoothness objective (design (h)).
  const Result eff = run_vi_tune(with_games({"plan", "refrender", "--knob", "max_frame_latency=1,2", "--objective", "efficiency", "--json"}));
  VI_REQUIRE(eff.exit_code == 0);
  VI_CHECK(parse_json(eff.out).find("sweep")->find("latency_limit_ms")->is_null());
  // In-process capture measures no DisplayLatency, so the limit can never be shown to hold: the plan says so.
  const Result inproc = run_vi_tune(with_games({"plan", "refrender", "--knob", "max_frame_latency=1,2", "--capture", "inproc"}));
  VI_REQUIRE(inproc.exit_code == 0);
  VI_CHECK(inproc.err.find("measures no DisplayLatency") != std::string::npos);
}

// `games show` echoes the manifest's benchmark.window: the ETW frame-window rule of a fixed-work benchmark (refrender:
// app_frame_id), and says that it does not apply to a timed window (gtav_enhanced). Read-only.
VI_TEST(games_show_echoes_the_benchmark_window) {
  (void)setup();
  const Result text = run_vi_tune(with_games({"games", "show", "refrender"}));
  VI_REQUIRE(text.exit_code == 0);
  VI_CHECK(text.out.find("  benchmark: cli, measured in frames; ETW frame window: app_frame_id (benchmark.window)") !=
           std::string::npos);
  const Result js = run_vi_tune(with_games({"games", "show", "refrender", "--json"}));
  VI_REQUIRE(js.exit_code == 0);
  VI_CHECK(*parse_json(js.out).find("benchmark")->find("window")->as_string() == "app_frame_id");
  const Result timed = run_vi_tune(with_games({"games", "show", "gtav_enhanced"}));
  VI_REQUIRE(timed.exit_code == 0);
  VI_CHECK(timed.out.find("  benchmark: none, measured in seconds (a timed window: benchmark.window does not apply)") !=
           std::string::npos);
}
