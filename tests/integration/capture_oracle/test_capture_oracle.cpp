// capture_oracle / capture_oracle_fg (docs/PHASE1_DESIGN.md "a_validation" (1) and (2); LABELS integration privileged
// gpu; MUST-RUN W4 under OA-4). A live ETW capture of the stand-in renderer is matched frame by frame against the
// renderer's in-process ground truth (frames_inproc.csv). The match key is the Intel-PresentMon provider frame id
// (FrameRecord::app_frame_id), which refrender sets to its own frame_id (src/refrender/markers.h).
//   (a) the ETW app frames whose provider id is in the measured range are exactly the in-process frames: none
//       duplicated, none missing, none after the renderer's post-roll frames (aval::window_complete: frames after the
//       measured window may be missing at exit, frames inside it may not);
//   (b) every matched record has FrameType Application;
//   (c) its PresentStartTime lies in [qpc_present_begin, qpc_present_end] of its in-process row (same QPC timebase;
//       a consistency check, not a timing threshold);
//   (d) health.valid().
// capture_oracle generates no frames, so every record of the renderer is checked: an extra display row of a measured
// frame fails (a), any other FrameType fails (b). Filtering on IsAppFrame first would make (b) vacuous: capture
// derives IsAppFrame from the FrameType (pm_session.cpp, DisplayIndexing appIndex).
// capture_oracle_fg runs the same with frame_gen=on and xell=on and asserts (a)-(d) for application frames only;
// generated frames are counted and printed, never asserted (whether the driver reports Intel XeSS-FG frame types
// is UNVERIFIED; the campaign records it).
//
// Exits 77 while real-time ETW is not permitted (neither Performance Log Users nor elevated: owner action OA-4),
// without the PresentMon subset, or without an interactive desktop. The executable is test_capture_*.exe so capture's
// stale-session sweep treats its VI-Capture-<pid> session as live (vi::capture::is_capture_image_name). The renderer
// window is small, windowed and never activated (refrender_noactivate.cpp); the run lasts 1,020 frames plus the
// renderer's default post-roll (refrender --post-roll-frames, vi::refrender::kDefaultPostRollFrames).
#include <windows.h>

#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "aval_util.h"
#include "vi/capture/capture.h"
#include "vi/core/test.h"
#include "vi/refrender/settings.h"

namespace {

using vi::aval::fail;

constexpr uint32_t kWarmupFrames = 120;
constexpr uint32_t kBenchFrames = 900;

// A light scene in a small window at vsync 1: every present of a flip-model swap chain then reaches the screen, so no
// frame is held back as an undisplayed present.
const wchar_t kSettings[] =
    L"--set pm_markers=on --set output_mode=windowed --set width=640 --set height=360 --set vsync=1"
    L" --set object_count=2000 --set particle_count=20000 --set shading_iterations=8 --set cpu_workers=2"
    L" --set cpu_sim_iterations=200";

void run_oracle(bool frame_gen, const wchar_t* name) {
  const auto privilege = vi::capture::probe_capture_privilege();
  if (privilege.level == vi::capture::CapturePrivilege::None)
    VI_SKIP("real-time ETW not permitted (OA-4): " + privilege.owner_action);
  if (!vi::capture::presentmon_available()) VI_SKIP("built without the PresentMon subset");
  if (!vi::aval::interactive_desktop()) VI_SKIP("no interactive desktop for the renderer window");

  const auto out = vi::aval::fresh_data_dir(name) / L"run";
  vi::capture::EtwPresentCapture capture;
  vi::capture::CaptureConfig cfg;
  cfg.stop_stale_on_conflict = false;  // never stop a session this test did not create
  if (auto s = capture.start(cfg); !s) fail("capture start: " + s.error().message + " " + s.error().owner_action);

  std::wstring args = L"--bench-frames " + std::to_wstring(kBenchFrames) + L" --warmup-frames " +
                      std::to_wstring(kWarmupFrames) + L" --max-seconds 600 --out " + vi::aval::quoted(out) + L" " +
                      kSettings;
  if (frame_gen) args += L" --set frame_gen=on --set xell=on";
  // The renderer creates its device and swap chain before its first present, long after the target is added.
  vi::procctl::LaunchedProcess child = vi::aval::launch(vi::aval::exe_dir() / L"refrender_noactivate.exe", args);
  const uint32_t pid = child.identity.pid;
  capture.add_target_pid(pid);
  const auto code = vi::aval::wait_exit(child, std::chrono::minutes(15));
  if (!code) fail("the renderer did not finish within 15 minutes");
  if (frame_gen && *code == static_cast<uint32_t>(vi::refrender::kExitFeatureUnavailable))
    VI_SKIP("XeSS-FG / XeLL unavailable on this machine (refrender exit 5)");
  if (*code != 0) fail("the renderer exited with code " + std::to_string(*code));

  const std::vector<vi::aval::InprocFrame> inproc = vi::aval::read_inproc_frames(out / L"frames_inproc.csv");
  VI_REQUIRE(inproc.size() == kBenchFrames);
  VI_REQUIRE(inproc.front().frame_id == kWarmupFrames);
  const uint32_t first = inproc.front().frame_id, last = inproc.back().frame_id;
  const auto post_roll = vi::aval::at(vi::aval::read_json(out / L"summary.json"), {"frames", "post_roll"}).as_uint64();
  VI_REQUIRE(post_roll.has_value());
  capture.stop(inproc.back().present_end);
  std::vector<vi::capture::FrameRecord> records;
  capture.poll(records);
  const vi::capture::Health health = capture.health();

  std::vector<uint32_t> app_ids;
  std::unordered_map<uint32_t, const vi::capture::FrameRecord*> by_id;
  size_t own = 0, app_without_id = 0, generated = 0;
  for (const auto& r : records) {
    if (r.process_id != pid) continue;
    ++own;
    if (frame_gen && (!r.is_app_frame || r.frame_type == "Intel XeSS-FG")) {
      ++generated;
      continue;
    }
    if (r.app_frame_id == 0) ++app_without_id;
    app_ids.push_back(r.app_frame_id);
    if (r.app_frame_id >= first && r.app_frame_id <= last) by_id.emplace(r.app_frame_id, &r);
  }
  const vi::aval::Coverage cov =
      vi::aval::coverage(first, inproc.size(), app_ids, static_cast<uint32_t>(*post_roll));

  uint64_t inproc_generated = 0;
  for (const auto& f : inproc) inproc_generated += f.fg_frames_presented > 0 ? f.fg_frames_presented - 1 : 0;
  std::printf("    records=%zu (pid %u) app=%zu matched=%zu missing=%s duplicated=%s post-roll=%zu of %llu outside=%zu "
              "app_without_id=%zu\n",
              own, pid, app_ids.size(), by_id.size(), vi::aval::id_list(cov.missing).c_str(),
              vi::aval::id_list(cov.duplicated).c_str(), cov.post_roll, static_cast<unsigned long long>(*post_roll),
              cov.outside, app_without_id);
  std::printf("    observation: generated frames ETW=%zu in-process=%llu; health events_lost=%llu buffers_lost=%llu "
              "overflowed=%llu max_fill=%.1f%% released_at_end=%llu incomplete_at_end=%llu\n",
              generated, static_cast<unsigned long long>(inproc_generated),
              static_cast<unsigned long long>(health.events_lost), static_cast<unsigned long long>(health.buffers_lost),
              static_cast<unsigned long long>(health.overflowed_presents), health.max_buffer_fill_pct,
              static_cast<unsigned long long>(health.released_at_end),
              static_cast<unsigned long long>(health.incomplete_at_end));

  // (a)
  VI_CHECK(cov.duplicated.empty());
  VI_CHECK_EQ(cov.outside, size_t{0});
  VI_CHECK(cov.missing.empty());
  VI_CHECK(vi::aval::window_complete(cov));
  // (b), (c)
  size_t wrong_type = 0, outside_present = 0;
  for (const auto& f : inproc) {
    const auto it = by_id.find(f.frame_id);
    if (it == by_id.end()) continue;
    const vi::capture::FrameRecord& r = *it->second;
    if (r.frame_type != "Application") {
      if (wrong_type++ == 0) std::printf("    frame %u: FrameType %s\n", f.frame_id, r.frame_type.c_str());
    }
    const auto start = static_cast<int64_t>(r.present_start_qpc);
    if (start < f.present_begin || start > f.present_end) {
      if (outside_present++ == 0)
        std::printf("    frame %u: PresentStartTime %lld outside [%lld, %lld]\n", f.frame_id,
                    static_cast<long long>(start), static_cast<long long>(f.present_begin),
                    static_cast<long long>(f.present_end));
    }
  }
  VI_CHECK_EQ(wrong_type, size_t{0});
  VI_CHECK_EQ(outside_present, size_t{0});
  // (d)
  VI_CHECK(health.valid());
}

}  // namespace

VI_TEST(oracle_app_frames) { run_oracle(false, L"capture_oracle"); }

VI_TEST(oracle_frame_gen) { run_oracle(true, L"capture_oracle_fg"); }
