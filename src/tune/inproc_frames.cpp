// frames_inproc.csv -> FrameRecord (see vi/tune/inproc_frames.h).
#include "vi/tune/inproc_frames.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>

#include "vi/core/csv.h"

namespace vi::tune {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::optional<int64_t> to_i64(std::optional<std::string_view> f) {
  if (!f || f->empty()) return std::nullopt;
  int64_t v = 0;
  const auto r = std::from_chars(f->data(), f->data() + f->size(), v);
  if (r.ec != std::errc() || r.ptr != f->data() + f->size()) return std::nullopt;
  return v;
}

}  // namespace

std::expected<InprocFrames, std::string> parse_inproc_frames(std::string_view csv_text, int64_t qpc_frequency,
                                                             uint32_t pid) {
  if (qpc_frequency <= 0) return std::unexpected("frames_inproc.csv: invalid QPC frequency");
  struct Row {
    int64_t frame_id = 0, frame_start = 0, present_begin = 0, present_end = 0;
    std::optional<int64_t> gpu_begin, gpu_end, sync_refresh, sync_qpc, pso_misses;
  };
  std::vector<Row> rows;
  std::string err;
  const char* required[] = {"frame_id", "qpc_frame_start", "qpc_present_begin", "qpc_present_end"};
  auto header = csv::read_header(csv_text);
  if (!header) return std::unexpected("frames_inproc.csv: " + header.error().message);
  for (const char* r : required)
    if (!header->index(r)) return std::unexpected(std::string("frames_inproc.csv: missing column ") + r);
  auto n = csv::read(csv_text, [&](const csv::Row& r) {
    Row x;
    const auto fid = to_i64(r.get("frame_id"));
    const auto fs = to_i64(r.get("qpc_frame_start"));
    const auto pb = to_i64(r.get("qpc_present_begin"));
    const auto pe = to_i64(r.get("qpc_present_end"));
    if (!fid || !fs || !pb || !pe) {
      err = "frames_inproc.csv line " + std::to_string(r.line) + ": missing or malformed QPC fields";
      return false;
    }
    x.frame_id = *fid;
    x.frame_start = *fs;
    x.present_begin = *pb;
    x.present_end = *pe;
    x.gpu_begin = to_i64(r.get("gpu_begin_qpc"));
    x.gpu_end = to_i64(r.get("gpu_end_qpc"));
    x.sync_refresh = to_i64(r.get("dxgi_sync_refresh_count"));
    x.sync_qpc = to_i64(r.get("dxgi_sync_qpc"));
    x.pso_misses = to_i64(r.get("pso_misses"));
    rows.push_back(x);
    return true;
  });
  if (!n) return std::unexpected("frames_inproc.csv: " + n.error().message);
  if (!err.empty()) return std::unexpected(err);

  const double to_ms = 1000.0 / static_cast<double>(qpc_frequency);
  InprocFrames out;
  out.rows = rows.size();
  std::vector<double> periods;
  for (size_t i = 0; i < rows.size(); ++i) {
    const Row& r = rows[i];
    capture::FrameRecord f;
    f.application = "inproc";
    f.process_id = pid;
    f.present_runtime = "DXGI";
    f.frame_type = "Application";
    f.is_app_frame = true;
    f.frame_id = static_cast<uint32_t>(r.frame_id);
    f.app_frame_id = static_cast<uint32_t>(r.frame_id);
    f.time_in_qpc = static_cast<uint64_t>(r.present_begin);
    f.present_start_qpc = static_cast<uint64_t>(r.present_begin);
    f.cpu_start_qpc = static_cast<uint64_t>(r.frame_start);
    f.ms_in_present_api = static_cast<double>(r.present_end - r.present_begin) * to_ms;
    if (i > 0) {
      f.ms_between_app_start = static_cast<double>(r.frame_start - rows[i - 1].frame_start) * to_ms;
      f.ms_between_presents = static_cast<double>(r.present_begin - rows[i - 1].present_begin) * to_ms;
    } else {
      f.ms_between_app_start = kNaN;
      f.ms_between_presents = kNaN;
    }
    if (r.gpu_begin && r.gpu_end && *r.gpu_end >= *r.gpu_begin) {
      f.ms_gpu_busy = static_cast<double>(*r.gpu_end - *r.gpu_begin) * to_ms;
      f.ms_gpu_time = f.ms_gpu_busy;
    } else {
      f.ms_gpu_busy = f.ms_gpu_time = kNaN;
    }
    f.ms_cpu_busy = f.ms_cpu_wait = f.ms_gpu_wait = f.ms_gpu_latency = kNaN;
    f.ms_between_simulation_start = kNaN;
    f.ms_between_display_change = f.ms_until_displayed = f.ms_render_present_latency = kNaN;
    f.ms_display_latency = f.ms_displayed_time = kNaN;
    f.ms_pc_latency = f.ms_video_busy = f.ms_animation_error = f.animation_time = f.ms_flip_delay = kNaN;
    f.ms_all_input_to_photon_latency = f.ms_click_to_photon_latency = f.ms_instrumented_latency = kNaN;
    // The counter is cumulative since process start and the file holds measured rows only: the first row's value
    // includes every startup / warmup compile (outside the measurement window), so it is the baseline, not a delta.
    if (i > 0 && r.pso_misses && rows[i - 1].pso_misses && *r.pso_misses >= *rows[i - 1].pso_misses)
      f.pso_compile_count = static_cast<uint64_t>(*r.pso_misses - *rows[i - 1].pso_misses);
    out.records.push_back(std::move(f));
    if (i > 0 && r.sync_qpc && r.sync_refresh && rows[i - 1].sync_qpc && rows[i - 1].sync_refresh) {
      const int64_t dq = *r.sync_qpc - *rows[i - 1].sync_qpc;
      const int64_t dr = *r.sync_refresh - *rows[i - 1].sync_refresh;
      if (dq > 0 && dr > 0) periods.push_back(static_cast<double>(dq) * to_ms / static_cast<double>(dr));
    }
  }
  if (!periods.empty()) {
    std::sort(periods.begin(), periods.end());
    const size_t m = periods.size();
    out.vblank_ms = m % 2 ? periods[m / 2] : (periods[m / 2 - 1] + periods[m / 2]) / 2.0;
  }
  return out;
}

}  // namespace vi::tune
