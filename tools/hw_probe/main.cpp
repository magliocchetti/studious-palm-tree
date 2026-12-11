// hw_probe — aggregates every capability probe for THIS machine into config/hardware_profile.json.
//   hw_probe [--out <path>] [--no-bench] [--only cpu|gpu|gpu_ext|phase1]
// Sections run independently; a failure in one is recorded and does not abort the others.
//
// Without --only, a complete profile is written (replacing the file). With --only <section> and an existing
// --out file, only that section is replaced and every other key (including host_inventory.py's
// "host_environment") is kept; "partial_updates.<section>" records when it was re-probed. An existing file that
// is not a hardware profile is never overwritten by --only (exit 1), so a single-section probe cannot destroy a
// full profile. The phase1 section runs no benchmark (--no-bench is accepted and changes nothing for it).
// The committed profile is regenerated only on a quiet machine (docs/PHASE1_DESIGN.md, campaign M1); tests
// always pass --out.
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>

#include "phase1.h"
#include "vi/core/d3d12_agility.h"
#include "vi/core/fs.h"
#include "vi/core/json.h"
#include "vi/core/json_read.h"
#include "vi/core/log.h"
#include "vi/core/timer.h"
#include "vi/gpu/probe.h"
#include "vi/gpu_ext/probe.h"
#include "vi/runtime/probe.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

namespace {

constexpr const char* kSchema = "studious-palm-tree/hardware_profile/1";
constexpr const char* kUsage = "usage: hw_probe [--out path] [--no-bench] [--only cpu|gpu|gpu_ext|phase1]\n";

std::string utc_now_iso8601() {
  SYSTEMTIME st;
  GetSystemTime(&st);
  char buf[32];
  std::snprintf(buf, sizeof buf, "%04u-%02u-%02uT%02u:%02u:%02uZ", st.wYear, st.wMonth, st.wDay, st.wHour,
                st.wMinute, st.wSecond);
  return buf;
}

template <class Fn>
vi::json::Value run_section(const char* name, Fn&& fn) {
  vi::Stopwatch sw;
  vi::json::Value v;
  try {
    v = fn();
  } catch (const std::exception& e) {
    VI_ERROR("section %s failed: %s", name, e.what());
    v["error"] = e.what();
  } catch (...) {
    VI_ERROR("section %s failed: unknown exception", name);
    v["error"] = "unknown exception";
  }
  VI_INFO("section %s done in %.1f ms", name, sw.elapsed_ms());
  return v;
}

bool known_section(std::string_view s) { return s == "cpu" || s == "gpu" || s == "gpu_ext" || s == "phase1"; }

}  // namespace

int main(int argc, char** argv) {
  std::string out = "config/hardware_profile.json";
  bool bench = true;
  std::string only;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--out") && i + 1 < argc) out = argv[++i];
    else if (!std::strcmp(argv[i], "--no-bench")) bench = false;
    else if (!std::strcmp(argv[i], "--only") && i + 1 < argc) only = argv[++i];
    else {
      std::fputs(kUsage, stderr);
      return 2;
    }
  }
  if (!only.empty() && !known_section(only)) {
    std::fputs(kUsage, stderr);
    return 2;
  }
  const std::filesystem::path out_path(out);

  // --only on an existing file: merge into it (validated BEFORE any probe runs, so a refusal costs nothing).
  vi::json::Value root;
  bool merging = false;
  std::error_code ec;
  if (!only.empty() && std::filesystem::exists(out_path, ec)) {
    auto text = vi::fs::read_file(out_path);
    if (!text) {
      VI_ERROR("cannot read %s for --only merge: %s", out.c_str(), text.error().message.c_str());
      return 1;
    }
    auto parsed = vi::json::parse(*text, vi::json::ParseOptions{.max_depth = 256, .allow_bom = true});
    const vi::json::Value* schema = parsed ? parsed->find("schema") : nullptr;
    if (!parsed || !parsed->is_object() || !schema || !schema->as_string() || *schema->as_string() != kSchema) {
      VI_ERROR("%s exists but is not a %s document; refusing to overwrite it with a single section (use another --out)",
               out.c_str(), kSchema);
      return 1;
    }
    root = std::move(*parsed);
    merging = true;
  }

  const std::string now = utc_now_iso8601();
  if (!merging) {
    root["schema"] = kSchema;
    root["generated_by"] = "tools/hw_probe";
    root["generated_utc"] = now;
    // phase1 has no benchmark sections: a phase1-only run never runs benchmarks.
    root["benchmarks_run"] = bench && only != "phase1";
  }
  if (only.empty() || only == "cpu") root["cpu"] = run_section("cpu", [&] { return vi::runtime::probe_cpu(bench); });
  if (only.empty() || only == "gpu") root["gpu"] = run_section("gpu", [&] { return vi::gpu::probe_gpu(bench); });
  if (only.empty() || only == "gpu_ext")
    root["gpu_ext"] = run_section("gpu_ext", [&] { return vi::gpu_ext::probe_gpu_ext(bench); });
  if (only.empty() || only == "phase1")
    root["phase1"] = run_section("phase1", [] { return vi::hw_probe::probe_phase1(); });
  if (merging) {
    vi::json::Value upd = vi::json::Value::object();
    upd["generated_utc"] = now;
    upd["benchmarks_run"] = bench && only != "phase1";
    root["partial_updates"][only] = upd;
  }

  // A fresh profile keeps the Phase 0 number format ("%.6g"). A merge re-serialises values it did not produce
  // (host_inventory.py writes full-precision floats), so it uses the shortest round-trip form, which keeps every
  // parsed value exactly (the text of a "%.6g" number may change, never its value).
  vi::json::DumpOptions dump;
  dump.indent = 2;
  dump.round_trip_doubles = merging;
  if (const auto w = vi::fs::atomic_write(out_path, root.dump(dump) + "\n"); !w) {
    VI_ERROR("cannot write %s: %s", out.c_str(), w.error().message.c_str());
    return 1;
  }
  VI_INFO("wrote %s", out.c_str());
  return 0;
}
