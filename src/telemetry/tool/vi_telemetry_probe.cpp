// vi_telemetry_probe: command-line front end of vi_telemetry (unelevated).
//
//   vi_telemetry_probe [--list-sources] [--env]      (either or both: one JSON object {"sources", "environment"})
//   vi_telemetry_probe --seconds N [--pid P] [--out log.jsonl] [--summary s.json] [--emi-hz HZ]
//                      [--no-emi] [--no-igcl] [--no-pdh] [--no-battery]
//
// --list-sources opens and closes every enabled source once (no sampling thread); --env prints the read-only
// environment fingerprint (HAGS, driver, OS build, power, display modes, background-noise heuristics; it waits
// ~2 s to measure Defender's CPU time). A --seconds run samples, then prints (or writes) the summary of the window
// covered by every available energy source. Exit codes: 0 ok, 1 runtime failure (incl. any exception), 2 usage
// error.
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <string>
#include <thread>

#include "vi/core/fs.h"
#include "vi/core/timer.h"
#include "vi/core/win.h"
#include "vi/runtime/topology.h"
#include "vi/telemetry/environment.h"
#include "vi/telemetry/telemetry.h"

using namespace vi::telemetry;

namespace {

void usage() {
  std::fprintf(stderr,
               "usage: vi_telemetry_probe [--list-sources] [--env]\n"
               "       vi_telemetry_probe --seconds N [--pid P] [--out log.jsonl] [--summary s.json] [--emi-hz HZ]\n"
               "                          [--no-emi] [--no-igcl] [--no-pdh] [--no-battery]\n");
}

std::string pretty(const vi::json::Value& v) {
  vi::json::DumpOptions o;
  o.indent = 2;
  o.round_trip_doubles = true;  // NaN -> null, exact doubles
  return v.dump(o);
}

vi::json::Value sources_json(const std::vector<SourceInfo>& infos) {
  vi::json::Value a = vi::json::Value::array();
  for (const auto& s : infos) {
    vi::json::Value v = vi::json::Value::object();
    v["kind"] = to_string(s.kind);
    v["available"] = s.available;
    v["reason"] = s.reason;
    v["version"] = s.version;
    v["hz"] = s.hz;
    v["channels"] = static_cast<uint64_t>(s.channels.size());
    v["meta"] = s.meta.is_null() ? vi::json::Value::object() : s.meta;
    a.push(v);
  }
  return a;
}

bool parse_double(const wchar_t* s, double& out) {
  wchar_t* end = nullptr;
  out = std::wcstod(s, &end);
  return end && *end == L'\0' && end != s;
}

bool parse_u32(const wchar_t* s, uint32_t& out) {
  wchar_t* end = nullptr;
  const unsigned long v = std::wcstoul(s, &end, 10);
  if (!end || *end != L'\0' || end == s || v > 0xFFFFFFFFul) return false;
  out = static_cast<uint32_t>(v);
  return true;
}

// Window covered by every available counter source: from the latest first sample to the earliest last sample.
std::pair<int64_t, int64_t> covered_window(const TelemetryLog& log) {
  int64_t b = INT64_MIN, e = INT64_MAX;
  bool any = false;
  for (SourceKind k : {SourceKind::Emi, SourceKind::Igcl}) {
    const SourceInfo* s = log.source(k);
    if (!s || !s->available) continue;
    int64_t first = INT64_MAX, last = INT64_MIN;
    for (const auto& x : log.samples)
      if (x.kind == k) {
        first = std::min(first, x.qpc);
        last = std::max(last, x.qpc);
      }
    if (first > last) continue;
    b = std::max(b, first);
    e = std::min(e, last);
    any = true;
  }
  if (!any) {
    b = INT64_MAX;
    e = INT64_MIN;
    for (const auto& x : log.samples) {
      b = std::min(b, x.qpc);
      e = std::max(e, x.qpc);
    }
    if (b > e) b = e = 0;
  }
  return {b, e};
}

int run(int argc, wchar_t** argv) {
  bool list = false, env = false;
  double seconds = -1;
  SamplerConfig cfg;
  std::filesystem::path out_path, summary_path;
  for (int i = 1; i < argc; ++i) {
    const std::wstring a = argv[i];
    const auto need = [&](const wchar_t*& v) {
      if (i + 1 >= argc) return false;
      v = argv[++i];
      return true;
    };
    const wchar_t* v = nullptr;
    if (a == L"--list-sources") list = true;
    else if (a == L"--env") env = true;
    else if (a == L"--seconds") {
      if (!need(v) || !parse_double(v, seconds) || !(seconds > 0) || seconds > 86400) return usage(), 2;
    } else if (a == L"--pid") {
      uint32_t pid = 0;
      if (!need(v) || !parse_u32(v, pid) || pid == 0) return usage(), 2;
      cfg.target_pid = pid;
    } else if (a == L"--out") {
      if (!need(v)) return usage(), 2;
      out_path = v;
    } else if (a == L"--summary") {
      if (!need(v)) return usage(), 2;
      summary_path = v;
    } else if (a == L"--emi-hz") {
      if (!need(v) || !parse_double(v, cfg.emi_hz) || !(cfg.emi_hz > 0) || cfg.emi_hz > 1000) return usage(), 2;
    } else if (a == L"--no-emi") cfg.emi = false;
    else if (a == L"--no-igcl") cfg.igcl = false;
    else if (a == L"--no-pdh") cfg.pdh = false;
    else if (a == L"--no-battery") cfg.battery = false;
    else {
      std::fprintf(stderr, "vi_telemetry_probe: unknown argument '%s'\n", vi::to_utf8(a).c_str());
      usage();
      return 2;
    }
  }
  // --list-sources and --env combine (the wave-1 demo runs both); --seconds is a sampling run on its own.
  const bool sampling = seconds > 0;
  if ((!list && !env && !sampling) || (sampling && (list || env))) {
    usage();
    return 2;
  }

  if (list || env) {
    vi::json::Value doc = vi::json::Value::object();
    if (list) doc["sources"] = sources_json(probe_sources(cfg));
    if (env) {
      const auto luid = cfg.adapter_luid ? cfg.adapter_luid : default_adapter_luid();
      if (!luid) {
        std::fprintf(stderr, "vi_telemetry_probe: DXGI enumerates no hardware adapter\n");
        return 1;
      }
      doc["environment"] = query_environment(*luid).to_json();
    }
    std::printf("%s\n", pretty(doc).c_str());
    return 0;
  }

  Sampler sampler(cfg);
  const auto infos = sampler.start();
  for (const auto& s : infos)
    std::fprintf(stderr, "  %-10s %s%s%s\n", to_string(s.kind), s.available ? "available" : "unavailable",
                 s.reason.empty() ? "" : ": ", s.reason.c_str());
  std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
  sampler.stop();
  const TelemetryLog log = sampler.snapshot();
  const auto [b, e] = covered_window(log);
  const WindowSummary summary = summarize(log, b, e, vi::runtime::system_topology());
  std::fprintf(stderr, "  %zu samples, %zu power events; summary window %.3f s\n", log.samples.size(),
               log.power_events.size(), summary.seconds);
  int rc = 0;
  if (!out_path.empty()) {
    if (auto r = log.write_jsonl(out_path); !r) {
      std::fprintf(stderr, "vi_telemetry_probe: --out: %s\n", r.error().c_str());
      rc = 1;
    }
  }
  const std::string text = pretty(summary.to_json());
  if (!summary_path.empty()) {
    if (auto r = vi::fs::atomic_write(summary_path, text + "\n"); !r) {
      std::fprintf(stderr, "vi_telemetry_probe: --summary: %s\n", r.error().message.c_str());
      rc = 1;
    }
  } else {
    std::printf("%s\n", text.c_str());
  }
  return rc;
}

}  // namespace

// Exit code 1 (never an abort) for anything the library throws: Sampler::start (event / thread creation),
// vi::runtime::system_topology() (topology APIs), allocation failures.
int wmain(int argc, wchar_t** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "vi_telemetry_probe: %s\n", e.what());
  } catch (...) {
    std::fprintf(stderr, "vi_telemetry_probe: unknown exception\n");
  }
  return 1;
}
