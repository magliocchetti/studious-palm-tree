#pragma once
// refrender command line (a contract shared with vi_tune's refrender manifest):
//
//   refrender [--settings P] [--set k=v]... [--bench-frames N | --bench-loops L] [--warmup-frames W]
//             [--post-roll-frames P] [--no-activate] [--max-seconds S] [--out DIR]
//             [--headless N --headless-size WxH --headless-out F] [--dump-settings-schema]
//
// Windowed fixed-work runs present P unmeasured frames after the measured ones (default kDefaultPostRollFrames;
// RunOptions::post_roll_frames). --no-activate shows the window without activating it (it never takes the focus).
//
// Exit codes: 0 ok; 1 runtime error; 2 usage; 3 device removed; 4 settings invalid; 5 feature unavailable.
// Without --out, windowed runs write into {data_dir}/refrender/out; headless runs write files only when asked.
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace vi::refrender {

struct CliArgs {
  std::optional<std::filesystem::path> settings_path;
  std::vector<std::string> overrides;  // "k=v"
  std::optional<uint64_t> bench_frames, bench_loops;
  uint32_t warmup_frames = 0;
  std::optional<uint32_t> post_roll_frames;
  bool no_activate = false;
  double max_seconds = 0;
  std::optional<std::filesystem::path> out_dir;
  std::optional<uint64_t> headless_frames;
  uint32_t headless_width = 320, headless_height = 200;
  std::optional<std::filesystem::path> headless_out;
  bool dump_settings_schema = false;
  bool help = false;
};

// Throws RefrenderError(kExitUsage) on malformed arguments (arguments as UTF-8).
CliArgs parse_cli(const std::vector<std::string>& args);
std::string cli_usage();

// Full program: parse, load settings, run (or dump the schema). Writes to stdout/stderr; returns the exit code.
int run_cli(const std::vector<std::string>& args);

}  // namespace vi::refrender
