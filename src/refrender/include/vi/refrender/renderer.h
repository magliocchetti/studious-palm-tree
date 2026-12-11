#pragma once
// The Track B3 reference renderer: vi_tune's stand-in workload and in-process ground-truth oracle.
//
// One frame: [latency sleep] -> simulation (cpu_workers jobs, deterministic by frame index) -> instance + constant
// upload into the vi::gpu::FrameRing (GPU upload heap) -> one command list: particles_cs (integer splat, order
// independent) -> scene pass (procedural cubes; Lambert + shading_iterations noise loop; colour + R16G16_FLOAT
// motion) -> IUpscaler (native: upscale_native_cs) -> tonemap_ps + digits_ps (frame id HUD) into the back buffer
// (or the headless target) -> Present. GPU timestamps bracket the command list.
//
// Windowed runs need the interactive desktop. Headless runs (no window, no swap chain) render into an RGBA8
// target, read every measured frame back and chain-hash it (determinism tests).
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/refrender/frame_record.h"
#include "vi/refrender/settings.h"

namespace vi::refrender {

enum class RunMode : uint8_t { Windowed, Headless };

// Upper bounds of the fixed-work options (RunOptions and the CLI; larger values are usage errors, exit 2): far
// beyond any real run, low enough that warmup + frames, loops x path_frames and seconds x QPC frequency never
// overflow.
inline constexpr uint64_t kMaxBenchFrames = 1'000'000'000'000ull;
inline constexpr uint64_t kMaxBenchLoops = 1'000'000'000ull;
inline constexpr double kMaxRunSeconds = 1.0e7;
// Upper bound of RunOptions::post_roll_frames / --post-roll-frames, and the CLI default for windowed fixed-work runs.
inline constexpr uint32_t kMaxPostRollFrames = 10000;
inline constexpr uint32_t kDefaultPostRollFrames = 4;

struct RunOptions {
  Settings settings;
  // Provenance echoed into summary.json.
  std::filesystem::path settings_path;
  std::string settings_file_sha256;

  RunMode mode = RunMode::Windowed;
  uint32_t headless_width = 320, headless_height = 200;

  // Fixed work: measured frames = bench_frames, or bench_loops x path_frames. Both 0: run until the window is
  // closed (or max_seconds). Headless runs require a frame count.
  uint64_t bench_frames = 0;
  uint64_t bench_loops = 0;
  uint32_t warmup_frames = 0;
  double max_seconds = 0;  // safety timeout only (exit_reason "timeout"); 0 = none
  // Windowed fixed-work runs only (ignored headless and without a frame count): frames rendered and presented AFTER
  // the measured ones, with the next frame ids and every marker, but not recorded. An external capture cannot
  // report an application's final presents (PresentMon emits a swap chain's last displayed present only once the
  // next one is displayed; vi/capture/capture.h stop()), so a measured window must end before them. After the last
  // present the run waits (bounded) until DXGI reports it displayed before releasing the swap chain.
  uint32_t post_roll_frames = 0;

  std::filesystem::path out_dir;       // frames_inproc.csv + summary.json (empty: no files)
  std::filesystem::path headless_out;  // last headless frame as binary PPM (P6) (empty: not written)

  bool activate_window = false;  // bench mode activates; tests show without activation (SW_SHOWNOACTIVATE)
  bool hash_instances = false;   // SHA-256 over every measured frame's instance array (CPU-side copy)
  bool keep_records = true;      // RunResult::records
  bool keep_last_image = false;  // RunResult::last_image (headless)
};

struct RunResult {
  int exit_code = kExitOk;
  std::string exit_reason;      // completed | timeout | window_closed | device_removed | error
  std::string error;            // human-readable failure (empty on success)
  std::vector<FrameRecord> records;  // measured frames only
  vi::json::Value summary;           // exactly what summary.json contains
  uint64_t frames_rendered = 0;      // warmup + measured
  uint64_t post_roll_rendered = 0;   // frames rendered after the measured ones (RunOptions::post_roll_frames)
  std::string image_sha256;          // headless: SHA-256 chain over every measured frame (rows tightly packed)
  std::string last_image_sha256;     // headless: SHA-256 of the last measured frame
  std::vector<uint8_t> last_image;   // RGBA8, tightly packed (keep_last_image)
  uint32_t image_width = 0, image_height = 0;
  std::string instance_sha256;       // hash_instances
  std::string scene_ps_sha256;       // SHA-256 of the scene_ps DXIL the PSO was built from
  bool debug_layer_active = false;
  uint32_t validation_errors = 0;
};

// Validates features (exit 5 / 4), creates the device and renders. Never throws for runtime failures: they are
// reported through exit_code / exit_reason / error (and summary.json when out_dir is set).
RunResult run(const RunOptions& options);

// Top-level keys every summary.json carries (the window smoke test checks them).
const std::vector<std::string>& summary_keys();

}  // namespace vi::refrender
