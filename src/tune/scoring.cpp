// Per-run scoring (see vi/tune/scoring.h).
#include "vi/tune/scoring.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

#include "vi/capture/frames.h"

namespace vi::tune {

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

double median_of(std::vector<double> v) {
  v.erase(std::remove_if(v.begin(), v.end(), [](double x) { return !std::isfinite(x); }), v.end());
  if (v.empty()) return kNaN;
  std::sort(v.begin(), v.end());
  const size_t n = v.size();
  return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

json::Value num(double d) { return std::isfinite(d) ? json::Value(d) : json::Value(); }

json::Value low_json(const LowMetric& l) {
  json::Value o = json::Value::object();
  o["fps"] = l.sufficient ? num(l.fps) : json::Value("insufficient");
  o["sufficient"] = l.sufficient;
  o["tail_frames"] = static_cast<uint64_t>(l.tail_frames);
  return o;
}

LowMetric low(const std::vector<double>& ms, double pct, double fps) {
  LowMetric l;
  l.tail_frames = vi::stats::tail_count(ms.size(), pct);
  l.sufficient = vi::stats::tail_sufficient(ms.size(), pct);
  l.fps = fps;
  return l;
}

bool in_window(uint64_t q, uint64_t b, uint64_t e) { return q >= b && q < e; }

}  // namespace

std::vector<capture::FrameRecord> select_target_stream(std::span<const capture::FrameRecord> records,
                                                       std::span<const uint32_t> pids) {
  std::map<std::pair<uint32_t, uint64_t>, size_t> app_counts;
  for (const capture::FrameRecord& r : records) {
    if (!pids.empty() && std::find(pids.begin(), pids.end(), r.process_id) == pids.end()) continue;
    auto& c = app_counts[{r.process_id, r.swap_chain_address}];
    if (r.is_app_frame) ++c;
  }
  if (app_counts.empty()) return {};
  auto best = app_counts.begin();
  for (auto it = app_counts.begin(); it != app_counts.end(); ++it)
    if (it->second > best->second) best = it;  // ties: the lowest (pid, swap chain)
  return capture::select_stream(records, best->first.first, best->first.second);
}

RunScore score_run(const ScoreInput& in) {
  RunScore s;
  const std::vector<double> app = capture::app_cadence_ms(in.records, in.qpc_begin, in.qpc_end);
  const std::vector<double> disp = capture::display_cadence_ms(in.records, in.qpc_begin, in.qpc_end);
  s.app_frames = app.size();
  s.display_intervals = disp.size();
  s.app = vi::stats::compute_frame_time_stats(app);
  s.display = vi::stats::compute_frame_time_stats(disp);
  s.app_low_1pct = low(app, 1.0, s.app.low_1pct_fps);
  s.app_low_01pct = low(app, 0.1, s.app.low_01pct_fps);
  s.display_low_1pct = low(disp, 1.0, s.display.low_1pct_fps);
  s.display_low_01pct = low(disp, 0.1, s.display.low_01pct_fps);
  s.median_app_interval_ms = median_of(app);

  if (!app.empty()) {
    std::vector<double> sorted = app;
    std::sort(sorted.begin(), sorted.end());
    for (int p = 0; p <= 100; ++p) s.app_quantiles_ms.push_back(vi::stats::percentile_sorted(sorted, p));
  }

  if (!disp.empty()) {
    const double med = median_of(disp);
    for (double d : disp)
      if (d > 1.5 * med) ++s.hitches;
    s.hitch_rate = static_cast<double>(s.hitches) / static_cast<double>(disp.size());
  }

  std::vector<double> gpu_busy, cpu_busy, cpu_wait, latency;
  size_t presents = 0, dropped = 0;
  for (const capture::FrameRecord& r : in.records) {
    const bool present_in = in_window(r.present_start_qpc ? r.present_start_qpc : r.time_in_qpc, in.qpc_begin, in.qpc_end);
    if (present_in) {
      ++presents;
      if (r.dropped) ++dropped;
      ++s.frame_types[r.frame_type.empty() ? std::string("Unknown") : r.frame_type];
      if (r.frame_type == kFrameTypeIntelFg) ++s.fg_frames;
      if (r.is_app_frame) {
        gpu_busy.push_back(r.ms_gpu_busy);
        cpu_busy.push_back(r.ms_cpu_busy);
        cpu_wait.push_back(r.ms_cpu_wait);
        s.pso_compiles += r.pso_compile_count;
      }
    }
    if (r.displayed && in_window(r.screen_qpc, in.qpc_begin, in.qpc_end) && std::isfinite(r.ms_display_latency))
      latency.push_back(r.ms_display_latency);
  }
  s.presents_in_window = presents;
  if (presents) s.dropped_pct = 100.0 * static_cast<double>(dropped) / static_cast<double>(presents);
  if (!latency.empty()) {
    std::sort(latency.begin(), latency.end());
    s.display_latency_p50_ms = vi::stats::percentile_sorted(latency, 50);
    s.display_latency_p99_ms = vi::stats::percentile_sorted(latency, 99);
  }
  s.median_gpu_busy_ms = median_of(gpu_busy);
  s.median_cpu_busy_ms = median_of(cpu_busy);
  s.median_cpu_wait_ms = median_of(cpu_wait);
  if (std::isfinite(s.median_app_interval_ms) && s.median_app_interval_ms > 0) {
    const double m = s.median_app_interval_ms;
    if (std::isfinite(s.median_gpu_busy_ms) && s.median_gpu_busy_ms >= 0.9 * m) s.bound_class = "gpu_bound";
    else if (std::isfinite(s.median_cpu_busy_ms) && s.median_cpu_busy_ms >= 0.9 * m) s.bound_class = "cpu_bound";
    else if (std::isfinite(s.median_cpu_wait_ms) && s.median_cpu_wait_ms >= 0.5 * m) s.bound_class = "sync_limited";
    else s.bound_class = "mixed";
  }
  if (in.telemetry) {
    s.pkg_avg_w = in.telemetry->pkg.avg_w;
    if (s.app_frames) s.joules_per_app_frame = vi::telemetry::joules_per_frame(*in.telemetry, s.app_frames);
  }
  s.vblank_ms = in.vblank_ms;
  if (std::isfinite(in.vblank_ms) && in.vblank_ms > 0 && !disp.empty()) {
    size_t off = 0;
    for (double d : disp)
      if (std::fabs(d - 2.0 * in.vblank_ms) > 0.5 * in.vblank_ms) ++off;
    s.cadence_error_frac = static_cast<double>(off) / static_cast<double>(disp.size());
  }
  s.fg_unverified = in.fg_requested && s.fg_frames == 0;
  return s;
}

json::Value RunScore::to_json() const {
  json::Value o = json::Value::object();
  o["app_frames"] = static_cast<uint64_t>(app_frames);
  o["display_intervals"] = static_cast<uint64_t>(display_intervals);
  o["presents_in_window"] = static_cast<uint64_t>(presents_in_window);
  // vi::stats returns a zeroed struct for an empty sample: report null, never a fake 0 ms.
  auto stat = [](double v, size_t n) { return n ? num(v) : json::Value(); };
  json::Value a = json::Value::object();
  a["avg_fps"] = stat(app.avg_fps, app.count);
  a["mean_ms"] = stat(app.mean_ms, app.count);
  a["p50_ms"] = stat(app.p50_ms, app.count);
  a["p99_ms"] = stat(app.p99_ms, app.count);
  a["p999_ms"] = stat(app.p999_ms, app.count);
  a["max_ms"] = stat(app.max_ms, app.count);
  a["low_1pct"] = low_json(app_low_1pct);
  a["low_01pct"] = low_json(app_low_01pct);
  o["app"] = std::move(a);
  json::Value d = json::Value::object();
  d["avg_fps"] = stat(display.avg_fps, display.count);
  d["p50_ms"] = stat(display.p50_ms, display.count);
  d["p99_ms"] = stat(display.p99_ms, display.count);
  d["p999_ms"] = stat(display.p999_ms, display.count);
  d["low_1pct"] = low_json(display_low_1pct);
  d["low_01pct"] = low_json(display_low_01pct);
  d["hitch_rate"] = num(hitch_rate);
  d["hitches"] = static_cast<uint64_t>(hitches);
  d["latency_p50_ms"] = num(display_latency_p50_ms);
  d["latency_p99_ms"] = num(display_latency_p99_ms);
  d["cadence_error_frac"] = num(cadence_error_frac);
  d["vblank_ms"] = num(vblank_ms);
  o["display"] = std::move(d);
  o["dropped_pct"] = num(dropped_pct);
  json::Value b = json::Value::object();
  b["class"] = bound_class;
  b["median_app_interval_ms"] = num(median_app_interval_ms);
  b["median_gpu_busy_ms"] = num(median_gpu_busy_ms);
  b["median_cpu_busy_ms"] = num(median_cpu_busy_ms);
  b["median_cpu_wait_ms"] = num(median_cpu_wait_ms);
  o["bound"] = std::move(b);
  o["pso_compiles"] = pso_compiles;
  o["pkg_avg_w"] = num(pkg_avg_w);
  o["joules_per_app_frame"] = num(joules_per_app_frame);
  o["fg_frames"] = static_cast<uint64_t>(fg_frames);
  o["fg_unverified"] = fg_unverified;
  json::Value ft = json::Value::object();
  for (const auto& [k, v] : frame_types) ft[k] = static_cast<uint64_t>(v);
  o["frame_types"] = std::move(ft);
  json::Value q = json::Value::array();
  for (double x : app_quantiles_ms) q.push(num(x));
  o["app_quantiles_ms"] = std::move(q);
  return o;
}

const char* to_string(Objective o) {
  switch (o) {
    case Objective::Smoothness: return "smoothness";
    case Objective::Latency: return "latency";
    case Objective::Efficiency: return "efficiency";
    case Objective::CadenceLock: return "cadence_lock";
  }
  return "?";
}

std::optional<Objective> objective_from_string(std::string_view s) {
  if (s == "smoothness") return Objective::Smoothness;
  if (s == "latency") return Objective::Latency;
  if (s == "efficiency") return Objective::Efficiency;
  if (s == "cadence_lock") return Objective::CadenceLock;
  return std::nullopt;
}

namespace {

double field(const json::Value& v, std::initializer_list<std::string_view> path) {
  const json::Value* cur = &v;
  for (std::string_view p : path) {
    cur = cur->find(p);
    if (!cur) return kNaN;
  }
  const auto d = cur->is_number() ? cur->as_double() : std::nullopt;
  return d ? *d : kNaN;
}

bool flag(const json::Value& v, std::initializer_list<std::string_view> path) {
  const json::Value* cur = &v;
  for (std::string_view p : path) {
    cur = cur->find(p);
    if (!cur) return false;
  }
  return cur->as_bool() == std::optional<bool>(true);
}

ObjectiveValue make(Objective o, double raw, bool higher_better, double tie, const char* unit, const char* why) {
  ObjectiveValue v;
  v.unit = unit;
  v.tie_break = tie;
  if (!std::isfinite(raw)) {
    v.reason = why;
    return v;
  }
  (void)o;
  v.raw = raw;
  v.oriented = higher_better ? raw : -raw;
  v.defined = true;
  return v;
}

}  // namespace

ObjectiveValue objective_value(const json::Value& s, Objective o) {
  switch (o) {
    case Objective::Smoothness: {
      const bool ok = flag(s, {"app", "low_1pct", "sufficient"});
      return make(o, ok ? field(s, {"app", "low_1pct", "fps"}) : kNaN, true, field(s, {"display", "hitch_rate"}), "fps",
                  "app-cadence 1% low insufficient (needs >= 20 tail frames)");
    }
    case Objective::Latency:
      return make(o, field(s, {"display", "latency_p99_ms"}), false, kNaN, "ms", "no DisplayLatency (no displayed frames)");
    case Objective::Efficiency: {
      const double fps = field(s, {"app", "avg_fps"});
      const double w = field(s, {"pkg_avg_w"});
      return make(o, (std::isfinite(fps) && std::isfinite(w) && w > 0) ? fps / w : kNaN, true, kNaN, "fps/W",
                  "no PKG power or no app frames");
    }
    case Objective::CadenceLock:
      return make(o, field(s, {"display", "cadence_error_frac"}), false, kNaN, "fraction",
                  "no display intervals or no vblank period");
  }
  return {};
}

ObjectiveValue objective_value(const RunScore& s, Objective o) { return objective_value(s.to_json(), o); }

double vblank_from_refresh_hz(uint32_t hz) { return hz ? 1000.0 / static_cast<double>(hz) : kNaN; }

}  // namespace vi::tune
