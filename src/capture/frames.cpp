// FrameRecord -> PresentMon-compatible CSV, and the measurement-window helpers.
#include <cmath>
#include <cstdio>
#include <functional>
#include <string_view>
#include <unordered_map>

#include "vi/capture/frames.h"
#include "vi/core/csv.h"

namespace vi::capture {

namespace {

enum class Kind : uint8_t { Text, Unsigned, Signed, Real, Flag };

struct Cell {
  Kind kind = Kind::Text;
  std::string text;
  uint64_t u = 0;
  int64_t i = 0;
  double d = 0;
};

using Getter = std::function<void(const FrameRecord&, Cell&)>;

Getter text(std::string FrameRecord::*m) {
  return [m](const FrameRecord& r, Cell& c) {
    c.kind = Kind::Text;
    c.text = r.*m;
  };
}
template <class T>
Getter unsigned_of(T FrameRecord::*m) {
  return [m](const FrameRecord& r, Cell& c) {
    c.kind = Kind::Unsigned;
    c.u = static_cast<uint64_t>(r.*m);
  };
}
Getter signed_of(int32_t FrameRecord::*m) {
  return [m](const FrameRecord& r, Cell& c) {
    c.kind = Kind::Signed;
    c.i = r.*m;
  };
}
Getter real(double FrameRecord::*m) {
  return [m](const FrameRecord& r, Cell& c) {
    c.kind = Kind::Real;
    c.d = r.*m;
  };
}
Getter flag(bool FrameRecord::*m) {
  return [m](const FrameRecord& r, Cell& c) {
    c.kind = Kind::Flag;
    c.u = (r.*m) ? 1u : 0u;
  };
}

const std::unordered_map<std::string_view, Getter>& getters() {
  static const std::unordered_map<std::string_view, Getter> table = {
      {"Application", text(&FrameRecord::application)},
      {"ProcessID", unsigned_of(&FrameRecord::process_id)},
      {"SwapChainAddress",
       [](const FrameRecord& r, Cell& c) {
         char buf[32];
         std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(r.swap_chain_address));
         c.kind = Kind::Text;
         c.text = buf;
       }},
      {"PresentRuntime", text(&FrameRecord::present_runtime)},
      {"SyncInterval", signed_of(&FrameRecord::sync_interval)},
      {"PresentFlags", unsigned_of(&FrameRecord::present_flags)},
      {"AllowsTearing", flag(&FrameRecord::allows_tearing)},
      {"PresentMode", text(&FrameRecord::present_mode)},
      {"FrameType", text(&FrameRecord::frame_type)},
      {"TimeInQPC", unsigned_of(&FrameRecord::time_in_qpc)},
      {"MsBetweenSimulationStart", real(&FrameRecord::ms_between_simulation_start)},
      {"MsBetweenPresents", real(&FrameRecord::ms_between_presents)},
      {"MsBetweenDisplayChange", real(&FrameRecord::ms_between_display_change)},
      {"MsInPresentAPI", real(&FrameRecord::ms_in_present_api)},
      {"MsRenderPresentLatency", real(&FrameRecord::ms_render_present_latency)},
      {"MsUntilDisplayed", real(&FrameRecord::ms_until_displayed)},
      {"MsPCLatency", real(&FrameRecord::ms_pc_latency)},
      {"CPUStartQPC", unsigned_of(&FrameRecord::cpu_start_qpc)},
      {"MsBetweenAppStart", real(&FrameRecord::ms_between_app_start)},
      {"MsCPUBusy", real(&FrameRecord::ms_cpu_busy)},
      {"MsCPUWait", real(&FrameRecord::ms_cpu_wait)},
      {"MsGPULatency", real(&FrameRecord::ms_gpu_latency)},
      {"MsGPUTime", real(&FrameRecord::ms_gpu_time)},
      {"MsGPUBusy", real(&FrameRecord::ms_gpu_busy)},
      {"MsGPUWait", real(&FrameRecord::ms_gpu_wait)},
      {"MsVideoBusy", real(&FrameRecord::ms_video_busy)},
      {"MsAnimationError", real(&FrameRecord::ms_animation_error)},
      {"AnimationTime", real(&FrameRecord::animation_time)},
      {"MsFlipDelay", real(&FrameRecord::ms_flip_delay)},
      {"MsAllInputToPhotonLatency", real(&FrameRecord::ms_all_input_to_photon_latency)},
      {"MsClickToPhotonLatency", real(&FrameRecord::ms_click_to_photon_latency)},
      {"MsInstrumentedLatency", real(&FrameRecord::ms_instrumented_latency)},
      // Extended (not printed by PresentMon's default CSV):
      {"FrameId", unsigned_of(&FrameRecord::frame_id)},
      {"AppFrameId", unsigned_of(&FrameRecord::app_frame_id)},
      {"Displayed", flag(&FrameRecord::displayed)},
      {"Dropped", flag(&FrameRecord::dropped)},
      {"IsAppFrame", flag(&FrameRecord::is_app_frame)},
      {"ScreenQPC", unsigned_of(&FrameRecord::screen_qpc)},
      {"PsoCompileCount", unsigned_of(&FrameRecord::pso_compile_count)},
      {"MsDisplayLatency", real(&FrameRecord::ms_display_latency)},
      {"MsDisplayedTime", real(&FrameRecord::ms_displayed_time)},
  };
  return table;
}

void append(std::vector<std::string>& v, std::initializer_list<const char*> names) {
  for (const char* n : names) v.emplace_back(n);
}

bool in_window(uint64_t q, uint64_t b, uint64_t e) { return q >= b && q < e; }
bool positive_finite(double v) { return std::isfinite(v) && v > 0.0; }

}  // namespace

std::vector<std::string> frame_csv_header(const CaptureConfig& c, bool extended) {
  // Column order and per-flag omissions of PresentMon v2.6.1 PresentMon/CsvOutput.cpp
  // WriteCsvHeader<pmon::util::metrics::FrameMetrics> without --v1/--v2 metrics, with --qpc_time.
  std::vector<std::string> h;
  append(h, {"Application", "ProcessID", "SwapChainAddress", "PresentRuntime", "SyncInterval", "PresentFlags"});
  if (c.track_display) append(h, {"AllowsTearing", "PresentMode"});
  if (c.track_frame_type) append(h, {"FrameType"});
  append(h, {"TimeInQPC", "MsBetweenSimulationStart", "MsBetweenPresents"});
  if (c.track_display) append(h, {"MsBetweenDisplayChange"});
  append(h, {"MsInPresentAPI", "MsRenderPresentLatency"});
  if (c.track_display) {
    append(h, {"MsUntilDisplayed"});
    // Upstream's header writes MsPCLatency only under track_display (its row writer does not): the header rule is
    // used for both here, so header and rows always agree.
    if (c.track_pc_latency) append(h, {"MsPCLatency"});
  }
  append(h, {"CPUStartQPC", "MsBetweenAppStart", "MsCPUBusy", "MsCPUWait"});
  if (c.track_gpu) append(h, {"MsGPULatency", "MsGPUTime", "MsGPUBusy", "MsGPUWait"});
  if (c.track_gpu_video) append(h, {"MsVideoBusy"});
  if (c.track_display) append(h, {"MsAnimationError", "AnimationTime", "MsFlipDelay"});
  if (c.track_input) append(h, {"MsAllInputToPhotonLatency", "MsClickToPhotonLatency"});
  if (c.track_app_timing) append(h, {"MsInstrumentedLatency"});
  if (extended) {
    append(h, {"FrameId", "AppFrameId", "Displayed", "Dropped", "IsAppFrame", "ScreenQPC", "PsoCompileCount",
               "MsDisplayLatency", "MsDisplayedTime"});
  }
  return h;
}

std::string write_frames_csv(std::span<const FrameRecord> records, const CaptureConfig& config, bool extended,
                             bool bom) {
  const auto header = frame_csv_header(config, extended);
  std::vector<const Getter*> cols;
  cols.reserve(header.size());
  for (const auto& name : header) cols.push_back(&getters().at(name));

  csv::Writer w(header);
  Cell cell;
  for (const auto& r : records) {
    for (const Getter* g : cols) {
      (*g)(r, cell);
      switch (cell.kind) {
        case Kind::Text: w.add(cell.text); break;
        case Kind::Unsigned:
        case Kind::Flag: w.add(cell.u); break;
        case Kind::Signed: w.add(cell.i); break;
        case Kind::Real: w.add(cell.d); break;
      }
    }
    w.end_row();
  }
  return bom ? std::string("\xEF\xBB\xBF") + w.str() : w.str();
}

std::vector<double> app_cadence_ms(std::span<const FrameRecord> records, uint64_t qpc_begin, uint64_t qpc_end) {
  std::vector<double> out;
  for (const auto& r : records) {
    if (!r.is_app_frame || !in_window(r.present_start_qpc, qpc_begin, qpc_end)) continue;
    const double v = positive_finite(r.ms_between_app_start) ? r.ms_between_app_start : r.ms_between_presents;
    if (positive_finite(v)) out.push_back(v);
  }
  return out;
}

std::vector<double> display_cadence_ms(std::span<const FrameRecord> records, uint64_t qpc_begin, uint64_t qpc_end) {
  std::vector<double> out;
  for (const auto& r : records) {
    if (!r.displayed || r.screen_qpc == 0 || !in_window(r.screen_qpc, qpc_begin, qpc_end)) continue;
    if (positive_finite(r.ms_between_display_change)) out.push_back(r.ms_between_display_change);
  }
  return out;
}

std::vector<FrameRecord> select_stream(std::span<const FrameRecord> records, uint32_t pid, uint64_t swap_chain) {
  std::vector<FrameRecord> out;
  for (const auto& r : records) {
    if (r.process_id == pid && r.swap_chain_address == swap_chain) out.push_back(r);
  }
  return out;
}

}  // namespace vi::capture
