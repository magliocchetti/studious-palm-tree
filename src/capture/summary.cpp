// summary.json of a capture run (docs/PHASE1_DESIGN.md "capture" (5)).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <utility>

#include "vi/capture/frames.h"
#include "vi/core/frame_stats.h"

namespace vi::capture {

namespace {

json::Value cadence_json(const std::vector<double>& ms, const char* source) {
  json::Value v = json::Value::object();
  v["source"] = source;
  v["stats"] = stats::to_json(stats::compute_frame_time_stats(ms));
  // A "low" averages only ceil(p * n) frames: report whether that tail is large enough to mean anything.
  v["tail_sufficient_1pct"] = stats::tail_sufficient(ms.size(), 1.0);
  v["tail_sufficient_01pct"] = stats::tail_sufficient(ms.size(), 0.1);
  return v;
}

json::Value percentiles_json(std::vector<double> values) {
  std::erase_if(values, [](double d) { return !std::isfinite(d); });
  std::sort(values.begin(), values.end());
  json::Value v = json::Value::object();
  v["count"] = static_cast<uint64_t>(values.size());
  if (values.empty()) {
    v["p50"] = nullptr;
    v["p99"] = nullptr;
  } else {
    v["p50"] = stats::percentile_sorted(values, 50.0);
    v["p99"] = stats::percentile_sorted(values, 99.0);
  }
  return v;
}

json::Value median_json(std::vector<double> values) {
  std::erase_if(values, [](double d) { return !std::isfinite(d); });
  if (values.empty()) return nullptr;
  std::sort(values.begin(), values.end());
  return stats::percentile_sorted(values, 50.0);
}

std::string hex_address(uint64_t a) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(a));
  return buf;
}

}  // namespace

json::Value summarize(std::span<const FrameRecord> records, const SummaryContext& ctx) {
  json::Value root = json::Value::object();
  root["schema"] = 1;
  root["tool"] = "vi_capture";
  root["source"] = ctx.source;
  root["presentmon_commit"] = std::string(presentmon_commit());
  json::Value window = json::Value::object();
  window["qpc_begin"] = ctx.qpc_begin;
  // UINT64_MAX means "unbounded"; written as null (JSON readers lose precision above 2^53).
  if (ctx.qpc_end == UINT64_MAX) {
    window["qpc_end"] = nullptr;
  } else {
    window["qpc_end"] = ctx.qpc_end;
  }
  window["app_cadence_by"] = "PresentStartTime in [qpc_begin, qpc_end)";
  window["display_cadence_by"] = "screen QPC in [qpc_begin, qpc_end)";
  root["window"] = window;

  json::Value health = json::Value::object();
  health["events_lost"] = ctx.health.events_lost;
  health["buffers_lost"] = ctx.health.buffers_lost;
  health["overflowed_presents"] = ctx.health.overflowed_presents;
  health["max_buffer_fill_pct"] = ctx.health.max_buffer_fill_pct;
  health["released_at_end"] = ctx.health.released_at_end;
  health["incomplete_at_end"] = ctx.health.incomplete_at_end;
  health["valid"] = ctx.health.valid();
  root["health"] = health;

  json::Value priv = json::Value::object();
  priv["level"] = to_string(ctx.privilege.level);
  priv["elevated"] = ctx.privilege.elevated;
  priv["perf_log_users_member"] = ctx.privilege.perf_log_users_member;
  priv["admin_deny_only"] = ctx.privilege.admin_deny_only;
  if (!ctx.privilege.owner_action.empty()) priv["owner_action"] = ctx.privilege.owner_action;
  root["privilege"] = priv;

  // Streams = (pid, swap chain), in first-seen order, then sorted by size (largest first, stable).
  std::vector<std::pair<uint32_t, uint64_t>> order;
  std::map<std::pair<uint32_t, uint64_t>, std::vector<FrameRecord>> streams;
  for (const auto& r : records) {
    const auto key = std::make_pair(r.process_id, r.swap_chain_address);
    auto [it, inserted] = streams.try_emplace(key);
    if (inserted) order.push_back(key);
    it->second.push_back(r);
  }
  std::stable_sort(order.begin(), order.end(),
                   [&](const auto& a, const auto& b) { return streams[a].size() > streams[b].size(); });

  json::Value out_streams = json::Value::array();
  for (const auto& key : order) {
    const auto& recs = streams[key];
    json::Value s = json::Value::object();
    s["application"] = recs.front().application;
    s["pid"] = key.first;
    s["swap_chain"] = hex_address(key.second);
    s["records"] = static_cast<uint64_t>(recs.size());

    std::vector<FrameRecord> in_window;
    for (const auto& r : recs) {
      if (r.present_start_qpc >= ctx.qpc_begin && r.present_start_qpc < ctx.qpc_end) in_window.push_back(r);
    }
    uint64_t app_frames = 0, app_not_displayed = 0, pso = 0;
    std::vector<double> latency, cpu_busy, gpu_busy;
    std::map<std::string, uint64_t> frame_types;
    for (const auto& r : in_window) {
      ++frame_types[r.frame_type];
      if (!r.is_app_frame) continue;
      ++app_frames;
      pso += r.pso_compile_count;
      if (r.displayed) {
        latency.push_back(r.ms_display_latency);
      } else {
        ++app_not_displayed;
      }
      cpu_busy.push_back(r.ms_cpu_busy);
      gpu_busy.push_back(r.ms_gpu_busy);
    }
    s["app_frames"] = app_frames;
    s["app_cadence"] = cadence_json(app_cadence_ms(recs, ctx.qpc_begin, ctx.qpc_end),
                                    "MsBetweenAppStart (per-frame fallback: MsBetweenPresents)");
    s["display_cadence"] = cadence_json(display_cadence_ms(recs, ctx.qpc_begin, ctx.qpc_end), "MsBetweenDisplayChange");
    s["dropped_pct"] = app_frames ? 100.0 * static_cast<double>(app_not_displayed) / static_cast<double>(app_frames)
                                  : 0.0;
    s["display_latency_ms"] = percentiles_json(latency);
    s["cpu_busy_ms_median"] = median_json(cpu_busy);
    s["gpu_busy_ms_median"] = median_json(gpu_busy);
    json::Value types = json::Value::object();
    for (const auto& [name, n] : frame_types) types[name] = n;
    s["frame_types"] = types;
    s["pso_compiles"] = pso;
    out_streams.push(s);
  }
  root["streams"] = out_streams;
  return root;
}

}  // namespace vi::capture
