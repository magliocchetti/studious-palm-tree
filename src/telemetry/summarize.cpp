// summarize(): per-window energy / power / utilisation / throttle summary of a TelemetryLog.
//
// Cumulative counters (EMI energy, IGCL energy and activity) are integrated EXACTLY: the counter is linearly
// interpolated in QPC at both window edges and differenced, so no energy is lost or double counted between
// adjacent windows. Rates use the SOURCE clock (EMI AbsoluteTime, IGCL timeStamp) interpolated the same way:
// W = dE x 3.6e-9 / (dT x 1e-7) for EMI. Gauges (PDH, battery, IGCL clocks) use the samples whose QPC lies in
// [qpc_begin, qpc_end).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "vi/core/frame_stats.h"
#include "vi/runtime/topology.h"
#include "vi/telemetry/sources.h"
#include "vi/telemetry/telemetry.h"

namespace vi::telemetry {
namespace {

std::vector<const RawSample*> samples_of(const TelemetryLog& log, SourceKind k) {
  std::vector<const RawSample*> out;
  for (const auto& s : log.samples)
    if (s.kind == k) out.push_back(&s);
  std::stable_sort(out.begin(), out.end(), [](const RawSample* a, const RawSample* b) { return a->qpc < b->qpc; });
  return out;
}

std::optional<size_t> channel_of(const SourceInfo* src, std::string_view name) {
  if (!src) return std::nullopt;
  for (size_t i = 0; i < src->channels.size(); ++i)
    if (src->channels[i] == name) return i;
  return std::nullopt;
}

double value_at(const RawSample& s, size_t idx) { return idx < s.values.size() ? s.values[idx] : kNaN; }

struct CounterPoint {
  int64_t qpc = 0;
  double value = 0;     // counter in its raw unit
  double time_raw = 0;  // source clock in its raw unit (x time_scale = seconds)
};

struct CounterSeries {
  std::vector<CounterPoint> p;
  double time_scale = 1.0;  // seconds per raw clock unit
  size_t size() const { return p.size(); }
};

// Points of one counter whose value AND source time are finite. `time_idx` absent: RawSample::source_time_s.
// Times stay in raw units (e.g. EMI 100 ns ticks): differences are taken BEFORE scaling, so a large absolute
// device clock never costs precision in a short interval.
CounterSeries counter_points(const std::vector<const RawSample*>& ss, size_t value_idx, std::optional<size_t> time_idx,
                             double time_scale) {
  CounterSeries c;
  c.time_scale = time_idx ? time_scale : 1.0;
  c.p.reserve(ss.size());
  for (const RawSample* s : ss) {
    const double v = value_at(*s, value_idx);
    const double t = time_idx ? value_at(*s, *time_idx) : s->source_time_s;
    if (std::isfinite(v) && std::isfinite(t)) c.p.push_back({s->qpc, v, t});
  }
  return c;
}

// Position of `q` on the sample sequence: point i plus `frac` of the interval [i, i+1] (frac = 0 on a sample).
struct Interp {
  bool ok = false;
  size_t i = 0;
  double frac = 0;
};

Interp locate(const std::vector<CounterPoint>& p, int64_t q) {
  Interp r;
  if (p.empty() || q < p.front().qpc || q > p.back().qpc) return r;
  // First point with qpc > q; the bracket is [it-1, it].
  auto it = std::upper_bound(p.begin(), p.end(), q, [](int64_t x, const CounterPoint& c) { return x < c.qpc; });
  r.ok = true;
  r.i = static_cast<size_t>(it - p.begin()) - 1;
  if (p[r.i].qpc != q && it != p.end())
    // Integer QPC differences first: exact for any absolute QPC magnitude.
    r.frac = static_cast<double>(q - p[r.i].qpc) / static_cast<double>(it->qpc - p[r.i].qpc);
  return r;
}

// f(at e) - f(at b) for a linearly interpolated field, computed as (sample difference) + (edge corrections) so no
// absolute magnitude enters the rounding: exact sample-to-sample differences stay exact.
template <class F>
double interpolated_delta(const std::vector<CounterPoint>& p, const Interp& b, const Interp& e, F field) {
  const auto edge = [&](const Interp& x) {
    return x.frac == 0 ? 0.0 : (field(p[x.i + 1]) - field(p[x.i])) * x.frac;
  };
  return (field(p[e.i]) - field(p[b.i])) + edge(e) - edge(b);
}

struct CounterDelta {
  bool ok = false;
  double d_value = kNaN;
  double d_time_s = kNaN;
  std::vector<double> interval_rates;  // per-interval d_value / d_time over intervals overlapping the window
};

CounterDelta counter_delta(const CounterSeries& c, int64_t b, int64_t e, const std::string& label,
                           std::vector<std::string>& invalid) {
  CounterDelta d;
  const auto& p = c.p;
  if (p.size() < 2) {
    invalid.push_back(label + ": fewer than 2 samples");
    return d;
  }
  const Interp vb = locate(p, b), ve = locate(p, e);
  if (!vb.ok || !ve.ok) {
    invalid.push_back(label + ": samples do not cover the window");
    return d;
  }
  bool decreased = false;
  for (size_t i = 0; i + 1 < p.size(); ++i) {
    if (p[i + 1].qpc <= b || p[i].qpc >= e) continue;  // interval does not overlap the window
    if (p[i + 1].value < p[i].value) decreased = true;
    const double dt = (p[i + 1].time_raw - p[i].time_raw) * c.time_scale;
    if (dt > 0) d.interval_rates.push_back((p[i + 1].value - p[i].value) / dt);
  }
  if (decreased) {
    invalid.push_back(label + ": counter decreased inside the window (reset)");
    return d;
  }
  d.ok = true;
  d.d_value = interpolated_delta(p, vb, ve, [](const CounterPoint& x) { return x.value; });
  d.d_time_s = interpolated_delta(p, vb, ve, [](const CounterPoint& x) { return x.time_raw; }) * c.time_scale;
  return d;
}

double p95(std::vector<double> v) {
  std::erase_if(v, [](double x) { return !std::isfinite(x); });
  if (v.empty()) return kNaN;
  std::sort(v.begin(), v.end());
  return stats::percentile_sorted(v, 95.0);
}

EnergyStats energy_stats(const CounterSeries& p, int64_t b, int64_t e, double joules_per_unit,
                         const std::string& label, std::vector<std::string>& invalid) {
  EnergyStats st;
  CounterDelta d = counter_delta(p, b, e, label, invalid);
  if (!d.ok) return st;
  st.energy_j = d.d_value * joules_per_unit;
  st.avg_w = d.d_time_s > 0 ? st.energy_j / d.d_time_s : kNaN;
  for (double& r : d.interval_rates) r *= joules_per_unit;
  st.p95_w = p95(std::move(d.interval_rates));
  return st;
}

double busy_pct(const CounterSeries& p, int64_t b, int64_t e, double busy_seconds_per_unit,
                const std::string& label, std::vector<std::string>& invalid) {
  CounterDelta d = counter_delta(p, b, e, label, invalid);
  if (!d.ok || !(d.d_time_s > 0)) return kNaN;
  return d.d_value * busy_seconds_per_unit / d.d_time_s * 100.0;
}

struct Gauge {
  double sum = 0, min = kNaN, max = kNaN;
  size_t n = 0;
  void add(double v) {
    if (!std::isfinite(v)) return;
    sum += v;
    min = n ? std::min(min, v) : v;
    max = n ? std::max(max, v) : v;
    ++n;
  }
  double mean() const { return n ? sum / static_cast<double>(n) : kNaN; }
};

bool in_window(const RawSample* s, int64_t b, int64_t e) { return s->qpc >= b && s->qpc < e; }

json::Value num(double d) { return std::isfinite(d) ? json::Value(d) : json::Value(nullptr); }

json::Value energy_json(const EnergyStats& s) {
  json::Value v = json::Value::object();
  v["energy_j"] = num(s.energy_j);
  v["avg_w"] = num(s.avg_w);
  v["p95_w"] = num(s.p95_w);
  return v;
}

std::string fmt(double v, const char* f = "%.3f") {
  char b[64];
  std::snprintf(b, sizeof b, f, v);
  return b;
}

}  // namespace

WindowSummary summarize(const TelemetryLog& log, int64_t qpc_begin, int64_t qpc_end, const runtime::Topology& topo) {
  WindowSummary s;
  s.qpc_begin = qpc_begin;
  s.qpc_end = qpc_end;
  auto& inv = s.invalid_reasons;
  if (log.qpc_freq <= 0) inv.push_back("log has no QPC frequency");
  if (qpc_end <= qpc_begin) inv.push_back("empty window (qpc_end <= qpc_begin)");
  s.seconds = log.qpc_freq > 0 ? static_cast<double>(qpc_end - qpc_begin) / static_cast<double>(log.qpc_freq) : 0;
  const int64_t b = qpc_begin, e = qpc_end;
  const bool window_ok = inv.empty();

  // ---- EMI: RAPL channels by NAME ----
  if (const SourceInfo* emi_src = log.source(SourceKind::Emi); window_ok && emi_src && emi_src->available) {
    const auto ss = samples_of(log, SourceKind::Emi);
    struct Want {
      const char* name;
      EnergyStats* out;
    } wants[] = {{emi::kRaplPkg, &s.pkg}, {emi::kRaplPp0, &s.pp0}, {emi::kRaplPp1, &s.pp1}, {emi::kRaplDram, &s.dram}};
    for (const auto& w : wants) {
      const auto vi = channel_of(emi_src, std::string(w.name) + emi::kEnergySuffix);
      const auto ti = channel_of(emi_src, std::string(w.name) + emi::kTimeSuffix);
      if (!vi || !ti) continue;  // channel not reported by this machine: stays NaN
      const auto pts = counter_points(ss, *vi, ti, emi::kSecondsPer100ns);
      *w.out = energy_stats(pts, b, e, emi::kJoulesPerPwh, std::string("emi ") + w.name, inv);
    }
  }

  // ---- IGCL ----
  if (const SourceInfo* ig = log.source(SourceKind::Igcl); window_ok && ig && ig->available) {
    const auto ss = samples_of(log, SourceKind::Igcl);
    const auto ch = [&](const char* n) { return channel_of(ig, n); };
    const auto ts = ch("timestamp_s");
    if (const auto en = ch("gpu_energy_j"); en && ts) {
      const auto pts = counter_points(ss, *en, ts, 1.0);
      if (pts.size() > 0) s.igcl_gpu = energy_stats(pts, b, e, 1.0, "igcl gpuEnergyCounter", inv);
    }
    struct Busy {
      const char* counter;
      const char* eng_active;
      const char* eng_ts;
      double* out;
    } busies[] = {{"global_activity_s", "engine_gt_active_us", "engine_gt_timestamp_us", &s.gpu_busy_pct},
                  {"render_compute_activity_s", "engine_render_active_us", "engine_render_timestamp_us",
                   &s.render_busy_pct},
                  {"media_activity_s", "engine_media_active_us", "engine_media_timestamp_us", &s.media_busy_pct}};
    for (const auto& bz : busies) {
      if (const auto ci = ch(bz.counter); ci && ts) {
        const auto pts = counter_points(ss, *ci, ts, 1.0);
        if (pts.size() >= 2) {
          *bz.out = busy_pct(pts, b, e, 1.0, std::string("igcl ") + bz.counter, inv);
          continue;
        }
      }
      // Fallback: ctlEngineGetActivity (activeTime / timestamp, both microseconds).
      if (const auto ai = ch(bz.eng_active), ti = ch(bz.eng_ts); ai && ti) {
        const auto pts = counter_points(ss, *ai, ti, 1e-6);
        if (pts.size() >= 2) *bz.out = busy_pct(pts, b, e, 1e-6, std::string("igcl ") + bz.eng_active, inv);
      }
    }
    // Gauges and verdicts over the samples inside the window.
    const auto clk = ch("gpu_clock_mhz"), act = ch("gpu_freq_actual_mhz"), tdp = ch("gpu_freq_tdp_mhz"),
               req = ch("gpu_freq_request_mhz"), thr = ch("gpu_freq_throttle_reasons"),
               pl = ch("gpu_power_limited"), tl = ch("gpu_temperature_limited");
    std::vector<double> clocks, clocks_fallback;
    Gauge g_act, g_tdp, g_req;
    size_t n_flags = 0, n_power_true = 0, n_power_unc = 0, n_thermal_true = 0, n_tdpreq = 0, n_tdp_below = 0;
    for (const RawSample* x : ss) {
      if (!in_window(x, b, e)) continue;
      igcl::FreqState fs;
      if (act) fs.actual_mhz = value_at(*x, *act);
      if (tdp) fs.tdp_mhz = value_at(*x, *tdp);
      if (req) fs.request_mhz = value_at(*x, *req);
      if (thr) fs.throttle_reasons = value_at(*x, *thr);
      if (clk) clocks.push_back(value_at(*x, *clk));
      if (fs.actual_mhz >= 0) clocks_fallback.push_back(fs.actual_mhz);
      if (fs.actual_mhz >= 0) g_act.add(fs.actual_mhz);
      if (fs.tdp_mhz >= 0) g_tdp.add(fs.tdp_mhz);
      if (fs.request_mhz >= 0) g_req.add(fs.request_mhz);
      if (fs.tdp_mhz >= 0 && fs.request_mhz >= 0) {
        ++n_tdpreq;
        if (fs.tdp_mhz < fs.request_mhz) ++n_tdp_below;
      }
      if (pl) {
        const double raw = value_at(*x, *pl);
        if (std::isfinite(raw)) {
          ++n_flags;
          const auto v = igcl::limit_verdict(igcl::LimitKind::Power, raw, fs);
          if (v == igcl::LimitVerdict::True) ++n_power_true;
          if (v == igcl::LimitVerdict::TrueUncorroborated) ++n_power_unc;
          if (tl && igcl::limit_verdict(igcl::LimitKind::Temperature, value_at(*x, *tl), fs) == igcl::LimitVerdict::True)
            ++n_thermal_true;
        }
      }
    }
    std::erase_if(clocks, [](double v) { return !(std::isfinite(v) && v >= 0); });
    if (clocks.empty()) clocks = std::move(clocks_fallback);
    if (!clocks.empty()) {
      std::vector<double> sorted = clocks;
      std::sort(sorted.begin(), sorted.end());
      double sum = 0;
      for (double c : sorted) sum += c;
      s.gpu_clock.avg_mhz = sum / static_cast<double>(sorted.size());
      s.gpu_clock.p5_mhz = stats::percentile_sorted(sorted, 5.0);
      s.gpu_clock.p95_mhz = stats::percentile_sorted(sorted, 95.0);
      s.gpu_clock.samples = sorted.size();
    }
    s.gpu_actual_mhz_avg = g_act.mean();
    s.gpu_tdp_mhz_avg = g_tdp.mean();
    s.gpu_request_mhz_avg = g_req.mean();
    if (n_flags) {
      s.power_limited_frac = static_cast<double>(n_power_true) / static_cast<double>(n_flags);
      s.power_limited_uncorroborated_frac = static_cast<double>(n_power_unc) / static_cast<double>(n_flags);
      s.thermal_limited_frac = static_cast<double>(n_thermal_true) / static_cast<double>(n_flags);
    }
    if (n_tdpreq) s.tdp_below_request_frac = static_cast<double>(n_tdp_below) / static_cast<double>(n_tdpreq);
  }

  // ---- PDH ----
  if (const SourceInfo* pdh_src = log.source(SourceKind::Pdh); window_ok && pdh_src && pdh_src->available) {
    const auto ss = samples_of(log, SourceKind::Pdh);
    struct Lp {
      size_t freq, perf;
      std::optional<size_t> limit;
      std::string cls;
    };
    std::vector<Lp> lps;
    std::vector<size_t> limit_channels;
    const std::string prefix = pdh::kCpuPrefix;
    const std::string freq_suffix = std::string(".") + pdh::kCpuFields[0];
    for (size_t i = 0; i < pdh_src->channels.size(); ++i) {
      const std::string& c = pdh_src->channels[i];
      if (c.size() <= prefix.size() + freq_suffix.size() || c.compare(0, prefix.size(), prefix) != 0 ||
          c.compare(c.size() - freq_suffix.size(), freq_suffix.size(), freq_suffix) != 0)
        continue;
      const std::string inst = c.substr(prefix.size(), c.size() - prefix.size() - freq_suffix.size());
      const auto perf = channel_of(pdh_src, prefix + inst + "." + pdh::kCpuFields[1]);
      if (!perf) continue;
      Lp lp{i, *perf, channel_of(pdh_src, prefix + inst + "." + pdh::kCpuFields[3]), "unknown"};
      if (const auto pi = pdh::parse_processor_instance(inst)) {
        const int ec = topo.efficiency_class_of(pi->group, pi->number);
        if (ec >= 0)
          if (const auto* cls = topo.find_class(static_cast<uint8_t>(ec))) lp.cls = cls->name;
      }
      if (lp.limit) limit_channels.push_back(*lp.limit);
      lps.push_back(std::move(lp));
    }
    std::map<std::string, Gauge> eff;
    Gauge g_limit, g_passive, g_gpu, g_t3d, g_shared;
    const auto passive = channel_of(pdh_src, pdh::kThermalMinPassiveLimitPct);
    const auto gpu_busy = channel_of(pdh_src, pdh::kGpuBusiestPct);
    const auto t3d = channel_of(pdh_src, pdh::kTarget3dPct);
    const auto tshared = channel_of(pdh_src, pdh::kTargetSharedBytes);
    size_t in_window_samples = 0;
    for (const RawSample* x : ss) {
      if (!in_window(x, b, e)) continue;
      ++in_window_samples;
      for (const auto& lp : lps) {
        const double f = value_at(*x, lp.freq), p = value_at(*x, lp.perf);
        if (std::isfinite(f) && std::isfinite(p)) eff[lp.cls].add(f * p / 100.0);
        if (lp.limit) g_limit.add(value_at(*x, *lp.limit));
      }
      if (passive) g_passive.add(value_at(*x, *passive));
      if (gpu_busy) g_gpu.add(value_at(*x, *gpu_busy));
      if (t3d) g_t3d.add(value_at(*x, *t3d));
      if (tshared) g_shared.add(value_at(*x, *tshared));
    }
    for (const auto& [cls, g] : eff)
      if (g.n) s.cpu_effective_mhz[cls] = g.mean();
    s.min_perf_limit_pct = g_limit.min;
    s.min_passive_limit_pct = g_passive.min;
    s.gpu_util_pct = g_gpu.mean();
    s.target_3d_util_pct = g_t3d.mean();
    s.target_shared_bytes_avg = g_shared.mean();
    s.target_shared_bytes_max = g_shared.max;
    // Counted directly: the GPU gauge is NaN on every sample when no adapter LUID resolved, which must not read as
    // "no PDH sample".
    if (in_window_samples == 0) s.notes.push_back("pdh: no sample inside the window");
  }

  // ---- battery / AC state ----
  bool ac_from_battery = false;
  if (const SourceInfo* bat = log.source(SourceKind::Battery); window_ok && bat && bat->available) {
    const auto ss = samples_of(log, SourceKind::Battery);
    const auto ac = channel_of(bat, "ac_online"), rate = channel_of(bat, "rate_mw");
    std::optional<bool> first_ac;
    bool mixed = false;
    Gauge g_w;
    for (const RawSample* x : ss) {
      if (!in_window(x, b, e)) continue;
      if (ac) {
        const double a = value_at(*x, *ac);
        if (std::isfinite(a)) {
          const bool on = a != 0;
          if (!first_ac) first_ac = on;
          else if (*first_ac != on) mixed = true;
        }
      }
      if (rate) g_w.add(battery::discharge_watts(value_at(*x, *rate)));
    }
    if (mixed) inv.push_back("battery: AC/DC state changed inside the window");
    if (first_ac && !mixed) {
      s.ac_online = first_ac;
      ac_from_battery = true;
      if (!*first_ac) s.battery_w = g_w.mean();
    }
  }

  // ---- power events ----
  std::optional<int64_t> last_source;  // latest GUID_ACDC_POWER_SOURCE value at or before the window end
  for (const auto& ev : log.power_events) {
    if (ev.kind == PowerEventKind::PowerSource && ev.qpc < e) last_source = ev.new_value;
    if (ev.initial || ev.qpc < b || ev.qpc >= e) continue;
    ++s.power_mode_changes;
    std::string when = log.qpc_freq > 0
                           ? " at +" + fmt(static_cast<double>(ev.qpc - b) / static_cast<double>(log.qpc_freq)) + " s"
                           : std::string();
    inv.push_back(std::string("power event (") + to_string(ev.kind) + "): " + ev.description + when);
  }
  if (!ac_from_battery && last_source) s.ac_online = *last_source == 0;

  // ---- notes ----
  // Research measured RAPL PP1 (0.013-0.044 W) and IGCL gpuEnergyCounter (~0.066 W) disagreeing near idle
  // (docs/research/PHASE1_RESEARCH_DIGEST.md), and which domain covers what on Lunar Lake is unverified. The design
  // (docs/PHASE1_DESIGN.md) asks for this caveat in EVERY report that carries a GPU energy figure, until the campaign
  // has cross-validated the two under load.
  if (std::isfinite(s.pp1.energy_j) || std::isfinite(s.igcl_gpu.energy_j)) {
    const auto w = [](const EnergyStats& x) { return std::isfinite(x.avg_w) ? fmt(x.avg_w) + " W" : std::string("n/a"); };
    s.notes.push_back("gpu_energy_sources_disagree: RAPL PP1 " + w(s.pp1) + " vs IGCL gpuEnergyCounter " +
                      w(s.igcl_gpu) +
                      "; neither is treated as 'GPU power' until the campaign cross-validates them (research)");
  }
  s.valid = inv.empty();
  return s;
}

double joules_per_frame(const WindowSummary& s, uint64_t presented_frames) {
  if (presented_frames == 0 || !std::isfinite(s.pkg.energy_j)) return kNaN;
  return s.pkg.energy_j / static_cast<double>(presented_frames);
}

json::Value WindowSummary::to_json() const {
  json::Value v = json::Value::object();
  v["qpc_begin"] = qpc_begin;
  v["qpc_end"] = qpc_end;
  v["seconds"] = num(seconds);
  v["valid"] = valid;
  auto& ir = v["invalid_reasons"] = json::Value::array();
  for (const auto& r : invalid_reasons) ir.push(r);
  auto& p = v["power"] = json::Value::object();
  p["pkg"] = energy_json(pkg);
  p["pp0"] = energy_json(pp0);
  p["pp1"] = energy_json(pp1);
  p["dram"] = energy_json(dram);
  p["igcl_gpu"] = energy_json(igcl_gpu);
  auto& g = v["gpu"] = json::Value::object();
  g["busy_pct"] = num(gpu_busy_pct);
  g["render_busy_pct"] = num(render_busy_pct);
  g["media_busy_pct"] = num(media_busy_pct);
  auto& c = g["clock"] = json::Value::object();
  c["avg_mhz"] = num(gpu_clock.avg_mhz);
  c["p5_mhz"] = num(gpu_clock.p5_mhz);
  c["p95_mhz"] = num(gpu_clock.p95_mhz);
  c["samples"] = static_cast<uint64_t>(gpu_clock.samples);
  g["actual_mhz_avg"] = num(gpu_actual_mhz_avg);
  g["tdp_mhz_avg"] = num(gpu_tdp_mhz_avg);
  g["request_mhz_avg"] = num(gpu_request_mhz_avg);
  g["power_limited_frac"] = num(power_limited_frac);
  g["power_limited_uncorroborated_frac"] = num(power_limited_uncorroborated_frac);
  g["thermal_limited_frac"] = num(thermal_limited_frac);
  g["tdp_below_request_frac"] = num(tdp_below_request_frac);
  g["pdh_util_pct"] = num(gpu_util_pct);
  auto& cpu = v["cpu"] = json::Value::object();
  auto& em = cpu["effective_mhz"] = json::Value::object();
  for (const auto& [k, mhz] : cpu_effective_mhz) em[k] = num(mhz);
  cpu["min_perf_limit_pct"] = num(min_perf_limit_pct);
  cpu["min_passive_limit_pct"] = num(min_passive_limit_pct);
  auto& t = v["target"] = json::Value::object();
  t["util_3d_pct"] = num(target_3d_util_pct);
  t["shared_bytes_avg"] = num(target_shared_bytes_avg);
  t["shared_bytes_max"] = num(target_shared_bytes_max);
  auto& pl = v["platform"] = json::Value::object();
  pl["ac_online"] = ac_online ? json::Value(*ac_online) : json::Value(nullptr);
  pl["battery_w"] = num(battery_w);
  pl["power_mode_changes"] = static_cast<uint64_t>(power_mode_changes);
  auto& n = v["notes"] = json::Value::array();
  for (const auto& x : notes) n.push(x);
  return v;
}

}  // namespace vi::telemetry
