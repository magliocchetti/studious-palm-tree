#include "vi/refrender/sim.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <vector>

#include "vi/runtime/job_system.h"

namespace vi::refrender {

namespace {

constexpr double kTwoPi = 2.0 * std::numbers::pi;

// 32-bit integer finaliser (xorshift-multiply; constants from the public "hash prospector" search). Bit-exact
// twin of vi_hash() in shaders/common.hlsli.
constexpr uint32_t hash32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// Uniform in [0, 1) from 24 hash bits (exact in float and double).
constexpr double unit(uint32_t h) { return static_cast<double>(h >> 8) * (1.0 / 16777216.0); }

struct ObjectRng {
  uint32_t state;
  double next() {
    state = hash32(state + 0x9e3779b9u);
    return unit(state);
  }
};

void hsv_to_rgb(double h, double s, double v, float out[3]) {
  const double hh = (h - std::floor(h)) * 6.0;
  const int i = static_cast<int>(hh) % 6;
  const double f = hh - std::floor(hh);
  const double p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
  double r = v, g = t, b = p;
  switch (i) {
    case 0: r = v; g = t; b = p; break;
    case 1: r = q; g = v; b = p; break;
    case 2: r = p; g = v; b = t; break;
    case 3: r = p; g = q; b = v; break;
    case 4: r = t; g = p; b = v; break;
    default: r = v; g = p; b = q; break;
  }
  out[0] = static_cast<float>(r);
  out[1] = static_cast<float>(g);
  out[2] = static_cast<float>(b);
}

Mat4 mul(const Mat4& a, const Mat4& b) {
  Mat4 r{};
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) {
      double s = 0;
      for (int k = 0; k < 4; ++k) s += static_cast<double>(a[i][k]) * b[k][j];
      r[i][j] = static_cast<float>(s);
    }
  return r;
}

}  // namespace

double path_t(uint64_t frame_index, uint32_t path_frames) {
  const uint32_t pf = std::max<uint32_t>(1, path_frames);
  return static_cast<double>(frame_index % pf) / static_cast<double>(pf);
}

uint64_t sim_chain(uint32_t seed, uint64_t frame_index, uint32_t iterations) {
  // Serial splitmix64-style chain: every step depends on the previous one, so the work is neither vectorisable
  // nor foldable; the result is a pure function of the arguments.
  uint64_t x = (static_cast<uint64_t>(seed) << 32) ^ (frame_index * 0x9e3779b97f4a7c15ull);
  for (uint32_t i = 0; i < iterations; ++i) {
    x += 0x9e3779b97f4a7c15ull;
    uint64_t z = x;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    x = z ^ (z >> 31);
  }
  return x;
}

void generate_instances(const SimParams& p, uint64_t frame_index, uint64_t chain, uint32_t begin, uint32_t end,
                        Instance* out) {
  const double t = path_t(frame_index, p.path_frames);
  const uint64_t prev_frame = frame_index == 0 ? p.path_frames - 1 : frame_index - 1;  // the path loops seamlessly
  const double tp = path_t(prev_frame, p.path_frames);
  const uint32_t token_base = static_cast<uint32_t>(chain ^ (chain >> 32));
  for (uint32_t i = begin; i < end; ++i) {
    ObjectRng rng{hash32(p.seed * 0x85ebca6bu ^ hash32(i))};
    const double r = 1.0 + (kSceneRadius - 1.0) * std::cbrt(rng.next());
    const double y = r * (2.0 * rng.next() - 1.0) * 0.6;
    const double ring = std::sqrt(std::max(r * r - y * y, 0.0));
    const double a0 = kTwoPi * rng.next();
    const int turns_idx = static_cast<int>(rng.next() * 4.0);  // 0..3 -> -2, -1, 1, 2 orbits per loop
    const double turns = turns_idx < 2 ? turns_idx - 2.0 : turns_idx - 1.0;
    const double scale = 0.12 + 0.25 * rng.next();
    double ax = 2.0 * rng.next() - 1.0, ay = 2.0 * rng.next() - 1.0, az = 2.0 * rng.next() - 1.0;
    const double len = std::sqrt(ax * ax + ay * ay + az * az);
    if (len < 1e-6) {
      ax = 0; ay = 1; az = 0;
    } else {
      ax /= len; ay /= len; az /= len;
    }
    const double spin_turns = (1.0 + std::floor(rng.next() * 3.0)) * (rng.next() < 0.5 ? -1.0 : 1.0);
    const double phase = kTwoPi * rng.next();
    const double hue = rng.next();

    Instance& o = out[i - begin];
    const double a = a0 + kTwoPi * turns * t, ap = a0 + kTwoPi * turns * tp;
    o.pos[0] = static_cast<float>(ring * std::cos(a));
    o.pos[1] = static_cast<float>(y);
    o.pos[2] = static_cast<float>(ring * std::sin(a));
    o.scale = static_cast<float>(scale);
    o.prev_pos[0] = static_cast<float>(ring * std::cos(ap));
    o.prev_pos[1] = static_cast<float>(y);
    o.prev_pos[2] = static_cast<float>(ring * std::sin(ap));
    o.spin = static_cast<float>(std::fmod(phase + kTwoPi * spin_turns * t, kTwoPi));
    o.axis[0] = static_cast<float>(ax);
    o.axis[1] = static_cast<float>(ay);
    o.axis[2] = static_cast<float>(az);
    o.prev_spin = static_cast<float>(std::fmod(phase + kTwoPi * spin_turns * tp, kTwoPi));
    hsv_to_rgb(hue, 0.55, 0.9, o.color);
    o.token = token_base ^ i;
  }
}

Simulator::Simulator(const SimParams& p) : p_(p) {
  if (p_.cpu_workers > 0) {
    vi::runtime::JobSystemConfig cfg;
    cfg.performance_workers = static_cast<int>(p_.cpu_workers);
    cfg.background_workers = 1;  // minimum; Background work is never submitted
    // No per-thread CPU sets / QoS / reserved core: the process-level policy (self_* settings or an external
    // procctl policy) must decide placement, as it would for a game's own threads.
    cfg.reserve_main_core = false;
    cfg.apply_thread_policies = false;
    jobs_ = std::make_unique<vi::runtime::JobSystem>(cfg);
  }
}

Simulator::~Simulator() = default;

uint64_t Simulator::step(uint64_t frame_index, std::span<Instance> out) {
  if (out.size() < p_.object_count) throw std::logic_error("Simulator::step: output span too small");
  const uint32_t n = p_.object_count;
  if (!jobs_) {
    const uint64_t chain = sim_chain(p_.seed, frame_index, p_.cpu_sim_iterations);
    generate_instances(p_, frame_index, chain, 0, n, out.data());
    return chain;
  }
  const uint32_t workers = p_.cpu_workers;
  const uint32_t per = (n + workers - 1) / workers;
  std::vector<uint64_t> chains(workers, 0);
  Instance* base = out.data();
  uint64_t* chain_out = chains.data();
  const SimParams& prm = p_;
  jobs_->parallel_for(0, workers, 1, [&prm, frame_index, base, chain_out, per, n](size_t b, size_t e) {
    for (size_t j = b; j < e; ++j) {
      const uint64_t c = sim_chain(prm.seed, frame_index, prm.cpu_sim_iterations);
      chain_out[j] = c;
      const uint32_t lo = static_cast<uint32_t>(std::min<uint64_t>(uint64_t{per} * j, n));
      const uint32_t hi = static_cast<uint32_t>(std::min<uint64_t>(uint64_t{per} * (j + 1), n));
      if (lo < hi) generate_instances(prm, frame_index, c, lo, hi, base + lo);
    }
  });
  for (uint32_t j = 1; j < workers; ++j)
    if (chains[j] != chains[0]) throw std::logic_error("Simulator::step: jobs disagree on the chain value");
  return chains[0];
}

void halton_jitter(uint64_t frame_index, float& jx, float& jy) {
  auto radical_inverse = [](uint32_t i, uint32_t base) {
    double f = 1.0, r = 0.0;
    while (i > 0) {
      f /= base;
      r += f * (i % base);
      i /= base;
    }
    return r;
  };
  const uint32_t idx = static_cast<uint32_t>(frame_index % 32) + 1;
  jx = static_cast<float>(radical_inverse(idx, 2) - 0.5);
  jy = static_cast<float>(radical_inverse(idx, 3) - 0.5);
}

Camera camera_for_frame(uint64_t frame_index, uint32_t path_frames, uint32_t width, uint32_t height,
                        float jitter_x_px, float jitter_y_px) {
  const double t = path_t(frame_index, path_frames);
  // Orbit distance 26 at height 5..9: the bounding sphere (radius kSceneBound) subtends at most ~22.6 degrees of the
  // 30-degree half field of view, i.e. it stays within ~0.72 of the NDC half-height, so the corners (NDC |x|=|y|=1
  // at any aspect) never show scene content.
  const double ang = kTwoPi * t;
  const double eye[3] = {26.0 * std::cos(ang), 7.0 + 2.0 * std::sin(2.0 * ang), 26.0 * std::sin(ang)};
  const double target[3] = {0, 0, 0};
  double f[3] = {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
  double fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
  for (double& c : f) c /= fl;
  const double up[3] = {0, 1, 0};
  double s[3] = {f[1] * up[2] - f[2] * up[1], f[2] * up[0] - f[0] * up[2], f[0] * up[1] - f[1] * up[0]};
  const double sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
  for (double& c : s) c /= sl;
  const double u[3] = {s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0]};
  auto dot = [](const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };

  // Right-handed view (camera looks down -z).
  Mat4 view{};
  view[0] = {static_cast<float>(s[0]), static_cast<float>(s[1]), static_cast<float>(s[2]),
             static_cast<float>(-dot(s, eye))};
  view[1] = {static_cast<float>(u[0]), static_cast<float>(u[1]), static_cast<float>(u[2]),
             static_cast<float>(-dot(u, eye))};
  view[2] = {static_cast<float>(-f[0]), static_cast<float>(-f[1]), static_cast<float>(-f[2]),
             static_cast<float>(dot(f, eye))};
  view[3] = {0, 0, 0, 1};

  // Right-handed perspective, depth 0 (near) .. 1 (far), vertical FOV 60 degrees.
  const double aspect = static_cast<double>(std::max<uint32_t>(width, 1)) / std::max<uint32_t>(height, 1);
  const double zn = 0.5, zf = 100.0;
  const double ys = 1.0 / std::tan(std::numbers::pi / 6.0), xs = ys / aspect;
  Mat4 proj{};
  proj[0] = {static_cast<float>(xs), 0, 0, 0};
  proj[1] = {0, static_cast<float>(ys), 0, 0};
  proj[2] = {0, 0, static_cast<float>(zf / (zn - zf)), static_cast<float>(zn * zf / (zn - zf))};
  proj[3] = {0, 0, -1, 0};

  Camera c;
  c.view = view;
  c.projection = proj;
  c.view_proj_nojit = mul(proj, view);
  // clip.w = -z_view, so a term m*z_view in row 0/1 shifts NDC by -m: shift by +2*jx/width (x right) and by
  // -2*jy/height (pixel y grows downwards).
  Mat4 pj = proj;
  pj[0][2] = static_cast<float>(-2.0 * jitter_x_px / std::max<uint32_t>(width, 1));
  pj[1][2] = static_cast<float>(2.0 * jitter_y_px / std::max<uint32_t>(height, 1));
  c.view_proj = mul(pj, view);
  for (int i = 0; i < 3; ++i) c.eye[i] = static_cast<float>(eye[i]);
  return c;
}

}  // namespace vi::refrender
