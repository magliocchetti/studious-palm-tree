// CPU simulation determinism: cpu_workers 0..4 produce byte-identical instance data (the per-job sim chain is the
// same in every job and instances are pure functions of (seed, frame, index)); the camera path loops seamlessly;
// and an end-to-end headless run gives identical instance and image hashes with 0 and 4 workers.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "refrender_test_util.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/sha256.h"
#include "vi/refrender/sim.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

using namespace vi::refrender;
using namespace vi::refrender::test;

namespace {

std::string hash_frames(uint32_t workers, uint32_t frames) {
  SimParams p;
  p.seed = 3;
  p.object_count = 5003;  // not a multiple of any worker count: uneven slices
  p.path_frames = 600;
  p.cpu_sim_iterations = 300;
  p.cpu_workers = workers;
  Simulator sim(p);
  std::vector<Instance> inst(p.object_count);
  vi::Sha256 h;
  for (uint32_t f = 0; f < frames; ++f) {
    const uint64_t chain = sim.step(f, inst);
    VI_CHECK_EQ(chain, sim_chain(p.seed, f, p.cpu_sim_iterations));
    h.update(std::as_bytes(std::span<const Instance>(inst)));
  }
  return h.finish_hex();
}

bool same_floats(const float* a, const float* b, size_t n) { return std::memcmp(a, b, n * sizeof(float)) == 0; }

}  // namespace

VI_TEST(instance_hash_independent_of_worker_count) {
  const std::string ref = hash_frames(0, 32);
  VI_CHECK_EQ(ref.size(), size_t{64});
  for (uint32_t w = 1; w <= 4; ++w) {
    const std::string h = hash_frames(w, 32);
    if (h != ref) std::printf("  cpu_workers=%u differs\n", w);
    VI_CHECK_EQ(h, ref);
  }
}

VI_TEST(sim_chain_and_instances_are_pure) {
  VI_CHECK_EQ(sim_chain(1, 5, 1000), sim_chain(1, 5, 1000));
  VI_CHECK(sim_chain(1, 5, 1000) != sim_chain(1, 6, 1000));
  VI_CHECK(sim_chain(1, 5, 1000) != sim_chain(2, 5, 1000));
  VI_CHECK(sim_chain(1, 5, 1000) != sim_chain(1, 5, 1001));
  SimParams p;
  p.object_count = 64;
  std::vector<Instance> a(64), b(64);
  generate_instances(p, 17, 99, 0, 64, a.data());
  generate_instances(p, 17, 99, 0, 32, b.data());
  generate_instances(p, 17, 99, 32, 64, b.data() + 32);
  VI_CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(Instance)) == 0);
  for (const Instance& i : a) {
    const float r = std::sqrt(i.pos[0] * i.pos[0] + i.pos[1] * i.pos[1] + i.pos[2] * i.pos[2]);
    VI_CHECK(r <= kSceneRadius + 1e-3f);
    VI_CHECK(r + i.scale * 1.7321f <= kSceneBound);  // the whole cube stays inside the scene bound
  }
}

VI_TEST(path_loops_seamlessly) {
  SimParams p;
  p.object_count = 256;
  p.path_frames = 600;
  std::vector<Instance> f0(256), f600(256), f599(256);
  generate_instances(p, 0, 0, 0, 256, f0.data());
  generate_instances(p, 600, 0, 0, 256, f600.data());
  generate_instances(p, 599, 0, 0, 256, f599.data());
  for (size_t i = 0; i < 256; ++i) {
    VI_CHECK(same_floats(f0[i].pos, f600[i].pos, 3));
    VI_CHECK(same_floats(f0[i].prev_pos, f599[i].pos, 3));  // frame 0's "previous" is the loop's last frame
    VI_CHECK(same_floats(&f0[i].prev_spin, &f599[i].spin, 1));
  }
  VI_CHECK_EQ(path_t(0, 600), 0.0);
  VI_CHECK_EQ(path_t(300, 600), 0.5);
  VI_CHECK_EQ(path_t(600, 600), 0.0);
}

// The separate view and projection a frame-generation path receives compose to the unjittered view-projection.
VI_TEST(camera_view_and_projection_compose) {
  for (uint64_t f : {uint64_t{0}, uint64_t{123}, uint64_t{1799}}) {
    const Camera c = camera_for_frame(f, 1800, 320, 200, 0.25f, -0.25f);
    double worst = 0;
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j) {
        double s = 0;
        for (int k = 0; k < 4; ++k) s += static_cast<double>(c.projection[i][k]) * c.view[k][j];
        worst = std::max(worst, std::fabs(s - c.view_proj_nojit[i][j]));
      }
    VI_CHECK(worst < 1e-5);
    VI_CHECK_EQ(c.projection[3][2], -1.0f);  // clip.w = -z_view
    VI_CHECK_EQ(c.view[3][3], 1.0f);
  }
}

VI_TEST(headless_runs_agree_across_worker_counts) {
  ensure_test_data_dir();
  std::string inst_ref, img_ref;
  for (int workers : {0, 4}) {
    Settings s = light_settings();
    s.set("cpu_workers", workers);
    RunOptions o = headless_options(s, 16);
    o.hash_instances = true;
    const RunResult r = run_or_skip(o);
    VI_REQUIRE(r.exit_code == kExitOk);
    VI_CHECK_EQ(r.instance_sha256.size(), size_t{64});
    if (inst_ref.empty()) {
      inst_ref = r.instance_sha256;
      img_ref = r.image_sha256;
    } else {
      VI_CHECK_EQ(r.instance_sha256, inst_ref);
      VI_CHECK_EQ(r.image_sha256, img_ref);
    }
  }
}
