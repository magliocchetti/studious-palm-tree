// hw_probe — aggregates every capability probe for THIS machine into config/hardware_profile.json.
//   hw_probe [--out <path>] [--no-bench] [--only cpu|gpu|gpu_ext]
// Sections run independently; a failure in one is recorded and does not abort the others.
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <string>

#include "vi/core/d3d12_agility.h"
#include "vi/core/json.h"
#include "vi/core/log.h"
#include "vi/core/timer.h"
#include "vi/gpu/probe.h"
#include "vi/gpu_ext/probe.h"
#include "vi/runtime/probe.h"

VI_D3D12_AGILITY_SDK_EXPORTS()

namespace {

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
      std::fprintf(stderr, "usage: hw_probe [--out path] [--no-bench] [--only cpu|gpu|gpu_ext]\n");
      return 2;
    }
  }

  vi::json::Value root;
  root["schema"] = "vi-native/hardware_profile/1";
  root["generated_by"] = "tools/hw_probe";
  root["generated_utc"] = utc_now_iso8601();
  root["benchmarks_run"] = bench;
  if (only.empty() || only == "cpu") root["cpu"] = run_section("cpu", [&] { return vi::runtime::probe_cpu(bench); });
  if (only.empty() || only == "gpu") root["gpu"] = run_section("gpu", [&] { return vi::gpu::probe_gpu(bench); });
  if (only.empty() || only == "gpu_ext")
    root["gpu_ext"] = run_section("gpu_ext", [&] { return vi::gpu_ext::probe_gpu_ext(bench); });

  std::ofstream f(out, std::ios::binary | std::ios::trunc);
  if (!f) {
    VI_ERROR("cannot write %s", out.c_str());
    return 1;
  }
  f << root.dump(2) << "\n";
  VI_INFO("wrote %s", out.c_str());
  return 0;
}
