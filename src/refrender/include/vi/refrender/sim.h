#pragma once
// Deterministic CPU side of the reference renderer: per-frame instance data and camera.
//
// Everything is a pure function of (seed, frame index, settings): t = (frame_index mod path_frames) / path_frames,
// so every configuration renders the same content for the same frame index (fixed-work benchmarking), and the
// path loops seamlessly (every orbit makes an integer number of turns per loop).
//
// CPU workload knob: each frame runs `cpu_workers` JobSystem jobs (or the calling thread when cpu_workers == 0),
// and every job first runs sim_chain(seed, frame, cpu_sim_iterations) - a serial dependency chain that cannot be
// vectorised or elided - then generates its contiguous slice of the instances. The chain result is identical in
// every job and is folded into each instance's `token`, so the instance data (and its hash) does not depend on how
// many workers ran: cpu_workers 0..N give byte-identical instances.
#include <array>
#include <cstdint>
#include <memory>
#include <span>

namespace vi::runtime {
class JobSystem;
}

namespace vi::refrender {

// 64 bytes, matches `Instance` in shaders/common.hlsli (StructuredBuffer stride 64).
struct Instance {
  float pos[3];
  float scale;
  float prev_pos[3];
  float spin;        // rotation angle (radians) about `axis` this frame
  float axis[3];     // unit length
  float prev_spin;
  float color[3];    // linear albedo
  uint32_t token;    // (sim chain result) ^ object index: proves the CPU work ran; unused by the shaders
};
static_assert(sizeof(Instance) == 64, "instance stride is part of the GPU contract");

struct SimParams {
  uint32_t seed = 1;
  uint32_t object_count = 20000;
  uint32_t path_frames = 1800;
  uint32_t cpu_sim_iterations = 2000;
  uint32_t cpu_workers = 3;  // 0: everything runs on the calling thread
};

// Path fraction in [0, 1) for a frame index.
double path_t(uint64_t frame_index, uint32_t path_frames);

// The per-job CPU work: `iterations` steps of a serial 64-bit mixing chain seeded by (seed, frame).
uint64_t sim_chain(uint32_t seed, uint64_t frame_index, uint32_t iterations);

// Instances [begin, end) of frame `frame_index` (pure function; `chain` is the sim_chain result).
void generate_instances(const SimParams& p, uint64_t frame_index, uint64_t chain, uint32_t begin, uint32_t end,
                        Instance* out);

// Runs one frame of simulation with p.cpu_workers jobs on its own JobSystem. Worker threads get no per-thread
// CPU-set or QoS policy (JobSystemConfig::apply_thread_policies = false, no reserved core): they follow the process
// defaults, so self_cpu_sets / an external procctl policy decide placement, exactly as for a game's own threads.
class Simulator {
 public:
  explicit Simulator(const SimParams& p);
  ~Simulator();
  Simulator(const Simulator&) = delete;
  Simulator& operator=(const Simulator&) = delete;

  const SimParams& params() const { return p_; }
  // Fills out[0 .. object_count). Returns the chain value every job agreed on (throws std::logic_error if two jobs
  // disagree, which would be a determinism bug).
  uint64_t step(uint64_t frame_index, std::span<Instance> out);

 private:
  SimParams p_;
  std::unique_ptr<vi::runtime::JobSystem> jobs_;
};

// ---- camera ------------------------------------------------------------------------------------------------------
// Row-major 4x4 (m[row][col]); clip = M * float4(p, 1) (column vectors). HLSL declares the CBV matrices row_major.
using Mat4 = std::array<std::array<float, 4>, 4>;

struct Camera {
  Mat4 view_proj{};          // with jitter
  Mat4 view_proj_nojit{};
  Mat4 view{};               // world -> view (right-handed, camera looks down -z)
  Mat4 projection{};         // view -> clip, without jitter (view_proj_nojit = projection * view)
  float eye[3]{};
};

// Scene geometry (world units): instance centres lie within kSceneRadius of the origin and every object/particle
// stays inside kSceneBound; the camera orbits at a distance that keeps that sphere well inside the view, so the
// output corners always show the background.
inline constexpr float kSceneRadius = 8.5f;
inline constexpr float kSceneBound = 10.0f;

// Camera for frame_index (orbit by path_t), perspective for `aspect` (width / height); jitter in pixels of a
// viewport of (width, height).
Camera camera_for_frame(uint64_t frame_index, uint32_t path_frames, uint32_t width, uint32_t height,
                        float jitter_x_px, float jitter_y_px);

// Halton(2,3) sub-pixel jitter in (-0.5, 0.5) for a frame (sequence index frame % 32 + 1).
void halton_jitter(uint64_t frame_index, float& jx, float& jy);

}  // namespace vi::refrender
