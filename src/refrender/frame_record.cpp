#include "vi/refrender/frame_record.h"

#include <cstdio>

#include "vi/core/csv.h"

namespace vi::refrender {

namespace {

constexpr int kXellColumns = 7;  // xell_frame_id .. xell_present_end_ns

std::string hr_hex(int32_t hr) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "0x%08X", static_cast<unsigned>(hr));
  return buf;
}

template <class T>
void opt(vi::csv::Writer& w, const std::optional<T>& v) {
  if (v) w.add(*v);
  else w.add(std::string_view());
}

}  // namespace

const std::vector<std::string>& frame_csv_columns() {
  static const std::vector<std::string> cols = {
      "frame_id",
      "qpc_frame_start",
      "qpc_sim_begin",
      "qpc_sim_end",
      "qpc_submit_begin",
      "qpc_submit_end",
      "qpc_present_begin",
      "qpc_present_end",
      "gpu_begin_qpc",
      "gpu_end_qpc",
      "dxgi_present_count",
      "dxgi_present_refresh_count",
      "dxgi_sync_refresh_count",
      "dxgi_sync_qpc",
      "dxgi_stats_hr",
      "last_present_count",
      "present_hr",
      "fg_frames_presented",
      "xell_frame_id",
      "xell_sim_start_ns",
      "xell_sim_end_ns",
      "xell_render_submit_start_ns",
      "xell_render_submit_end_ns",
      "xell_present_start_ns",
      "xell_present_end_ns",
      "upscaler",
      "pso_misses",
  };
  return cols;
}

std::string frames_to_csv(std::span<const FrameRecord> records) {
  vi::csv::Writer w(frame_csv_columns());
  for (const FrameRecord& r : records) {
    w.add(r.frame_id)
        .add(r.qpc_frame_start)
        .add(r.qpc_sim_begin)
        .add(r.qpc_sim_end)
        .add(r.qpc_submit_begin)
        .add(r.qpc_submit_end)
        .add(r.qpc_present_begin)
        .add(r.qpc_present_end);
    opt(w, r.gpu_begin_qpc);
    opt(w, r.gpu_end_qpc);
    opt(w, r.dxgi_present_count);
    opt(w, r.dxgi_present_refresh_count);
    opt(w, r.dxgi_sync_refresh_count);
    opt(w, r.dxgi_sync_qpc);
    w.add(r.dxgi_stats_hr ? hr_hex(*r.dxgi_stats_hr) : std::string());
    opt(w, r.last_present_count);
    w.add(r.present_hr ? hr_hex(*r.present_hr) : std::string());
    w.add(r.fg_frames_presented);
    if (r.xell) {
      w.add(r.xell->frame_id)
          .add(r.xell->sim_start_ns)
          .add(r.xell->sim_end_ns)
          .add(r.xell->render_submit_start_ns)
          .add(r.xell->render_submit_end_ns)
          .add(r.xell->present_start_ns)
          .add(r.xell->present_end_ns);
    } else {
      for (int i = 0; i < kXellColumns; ++i) w.add(std::string_view());
    }
    w.add(r.upscaler).add(r.pso_misses);
    w.end_row();
  }
  return w.str();
}

}  // namespace vi::refrender
