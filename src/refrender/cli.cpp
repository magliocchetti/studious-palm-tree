#include "vi/refrender/cli.h"

#include <charconv>
#include <cstdio>
#include <exception>

#include "vi/core/fs.h"
#include "vi/core/json.h"
#include "vi/core/win.h"
#include "vi/refrender/renderer.h"
#include "vi/refrender/settings.h"

namespace vi::refrender {

namespace {

[[noreturn]] void usage_error(const std::string& msg) { throw RefrenderError(kExitUsage, msg); }

uint64_t parse_u64(const std::string& flag, const std::string& v) {
  uint64_t out = 0;
  const auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
  if (ec != std::errc() || p != v.data() + v.size()) usage_error(flag + " expects a non-negative integer, got '" + v + "'");
  return out;
}

// A frame count in [1, max].
uint64_t parse_count(const std::string& flag, const std::string& v, uint64_t max) {
  const uint64_t n = parse_u64(flag, v);
  if (n == 0 || n > max) usage_error(flag + " must be in [1, " + std::to_string(max) + "]");
  return n;
}

double parse_seconds(const std::string& flag, const std::string& v) {
  double out = 0;
  const auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
  // from_chars accepts "inf"/"nan": both are rejected (NaN by !(out >= 0)), as is anything past kMaxRunSeconds.
  if (ec != std::errc() || p != v.data() + v.size() || !(out >= 0) || out > kMaxRunSeconds)
    usage_error(flag + " expects seconds in [0, " + std::to_string(static_cast<uint64_t>(kMaxRunSeconds)) + "], got '" +
                v + "'");
  return out;
}

}  // namespace

std::string cli_usage() {
  return "usage: refrender [--settings P] [--set k=v]... [--bench-frames N | --bench-loops L] [--warmup-frames W]\n"
         "                 [--post-roll-frames P] [--no-activate] [--max-seconds S] [--out DIR]\n"
         "                 [--headless N --headless-size WxH --headless-out F] [--dump-settings-schema]\n"
         "exit codes: 0 ok, 1 error, 2 usage, 3 device removed, 4 settings invalid, 5 feature unavailable\n";
}

CliArgs parse_cli(const std::vector<std::string>& args) {
  CliArgs a;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& f = args[i];
    auto value = [&]() -> const std::string& {
      if (i + 1 >= args.size()) usage_error(f + " needs a value");
      return args[++i];
    };
    if (f == "--settings") {
      a.settings_path = std::filesystem::path(vi::to_wide(value()));
    } else if (f == "--set") {
      a.overrides.push_back(value());
    } else if (f == "--bench-frames") {
      a.bench_frames = parse_count(f, value(), kMaxBenchFrames);
    } else if (f == "--bench-loops") {
      a.bench_loops = parse_count(f, value(), kMaxBenchLoops);
    } else if (f == "--warmup-frames") {
      const uint64_t w = parse_u64(f, value());
      if (w > 1000000) usage_error("--warmup-frames is limited to 1000000");
      a.warmup_frames = static_cast<uint32_t>(w);
    } else if (f == "--post-roll-frames") {
      const uint64_t p = parse_u64(f, value());
      if (p > kMaxPostRollFrames) usage_error("--post-roll-frames is limited to " + std::to_string(kMaxPostRollFrames));
      a.post_roll_frames = static_cast<uint32_t>(p);
    } else if (f == "--no-activate") {
      a.no_activate = true;
    } else if (f == "--max-seconds") {
      a.max_seconds = parse_seconds(f, value());
    } else if (f == "--out") {
      a.out_dir = std::filesystem::path(vi::to_wide(value()));
    } else if (f == "--headless") {
      a.headless_frames = parse_count(f, value(), kMaxBenchFrames);
    } else if (f == "--headless-size") {
      const std::string& v = value();
      const size_t x = v.find('x');
      if (x == std::string::npos) usage_error("--headless-size expects WxH");
      const uint64_t w = parse_u64(f, v.substr(0, x)), h = parse_u64(f, v.substr(x + 1));
      if (w == 0 || h == 0 || w > 16384 || h > 16384) usage_error("--headless-size out of range (1..16384)");
      a.headless_width = static_cast<uint32_t>(w);
      a.headless_height = static_cast<uint32_t>(h);
    } else if (f == "--headless-out") {
      a.headless_out = std::filesystem::path(vi::to_wide(value()));
    } else if (f == "--dump-settings-schema") {
      a.dump_settings_schema = true;
    } else if (f == "--help" || f == "-h") {
      a.help = true;
    } else {
      usage_error("unknown argument '" + f + "'");
    }
  }
  if (a.bench_frames && a.bench_loops) usage_error("--bench-frames and --bench-loops are mutually exclusive");
  if (a.headless_frames && (a.bench_frames || a.bench_loops))
    usage_error("--headless N already fixes the frame count (no --bench-frames/--bench-loops)");
  if (!a.headless_frames && a.headless_out) usage_error("--headless-out needs --headless N");
  if (a.headless_frames && a.post_roll_frames) usage_error("--post-roll-frames applies to windowed runs only");
  return a;
}

int run_cli(const std::vector<std::string>& args) {
  try {
    const CliArgs a = parse_cli(args);
    if (a.help) {
      std::fputs(cli_usage().c_str(), stdout);
      return kExitOk;
    }
    if (a.dump_settings_schema) {
      vi::json::DumpOptions o;
      o.indent = 2;
      o.round_trip_doubles = true;
      std::fputs((dump_settings_schema().dump(o) + "\n").c_str(), stdout);
      std::fflush(stdout);
      return kExitOk;
    }
    const LoadedSettings ls = load_settings(a.settings_path, a.overrides);
    RunOptions o;
    o.settings = ls.settings;
    o.settings_path = ls.path;
    o.settings_file_sha256 = ls.file_sha256;
    o.warmup_frames = a.warmup_frames;
    o.max_seconds = a.max_seconds;
    if (a.headless_frames) {
      o.mode = RunMode::Headless;
      o.bench_frames = *a.headless_frames;
      o.headless_width = a.headless_width;
      o.headless_height = a.headless_height;
      if (a.headless_out) o.headless_out = *a.headless_out;
      if (a.out_dir) o.out_dir = *a.out_dir;
    } else {
      o.mode = RunMode::Windowed;
      o.bench_frames = a.bench_frames.value_or(0);
      o.bench_loops = a.bench_loops.value_or(0);
      o.post_roll_frames = a.post_roll_frames.value_or(kDefaultPostRollFrames);
      o.activate_window = !a.no_activate;
      o.out_dir = a.out_dir ? *a.out_dir : vi::fs::data_dir() / "refrender" / "out";
    }
    o.keep_records = false;
    const RunResult r = run(o);
    vi::json::Value line = vi::json::Value::object();
    line["exit_code"] = r.exit_code;
    line["exit_reason"] = r.exit_reason;
    line["frames_rendered"] = r.frames_rendered;
    if (!r.error.empty()) line["error"] = r.error;
    if (!r.image_sha256.empty()) line["image_sha256"] = r.image_sha256;
    std::fputs((line.dump(0) + "\n").c_str(), stdout);
    std::fflush(stdout);
    return r.exit_code;
  } catch (const RefrenderError& e) {
    std::fprintf(stderr, "refrender: %s\n", e.what());
    if (e.exit_code() == kExitUsage) std::fputs(cli_usage().c_str(), stderr);
    return e.exit_code();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "refrender: %s\n", e.what());
    return kExitError;
  }
}

}  // namespace vi::refrender
