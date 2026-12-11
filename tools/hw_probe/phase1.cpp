// hw_probe phase1: capture / telemetry / procctl sections (each library optional at build time) and the summary.
// The D3D12 sections live in phase1_gpu.cpp. See phase1.h for the layout.
#include "phase1.h"

#include <windows.h>

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "vi/runtime/topology.h"

#if VI_HW_PROBE_HAVE_CAPTURE
#include "vi/capture/capture.h"
#endif
#if VI_HW_PROBE_HAVE_TELEMETRY
#include "vi/telemetry/environment.h"
#include "vi/telemetry/telemetry.h"
#endif
#if VI_HW_PROBE_HAVE_PROCCTL
#include "vi/procctl/procctl.h"
#endif

namespace vi::hw_probe {
namespace {

using json::Value;

// Unused (C4505 at /W4) when every optional library is linked.
[[maybe_unused]] Value absent(const char* library) {
  Value v = Value::object();
  v["status"] = kStatusAbsent;
  v["component"] = library;
  return v;
}

using detail::guarded;

// ---- capture ----------------------------------------------------------------------------------------------------
Value probe_capture() {
#if VI_HW_PROBE_HAVE_CAPTURE
  const capture::PrivilegeReport p = capture::probe_capture_privilege();
  Value v = Value::object();
  v["status"] = kStatusOk;
  Value pr = Value::object();
  pr["level"] = capture::to_string(p.level);
  pr["elevated"] = p.elevated;
  pr["perf_log_users_member"] = p.perf_log_users_member;
  pr["admin_deny_only"] = p.admin_deny_only;
  pr["query_error"] = p.query_error;
  pr["owner_action"] = p.owner_action;
  v["privilege"] = pr;
  v["presentmon_available"] = capture::presentmon_available();
  v["presentmon_commit"] = std::string(capture::presentmon_commit());
  // Design rule: the probe only REPORTS privilege state; no real-time ETW session is ever started here.
  v["etw_session_started"] = false;
  return v;
#else
  return absent("vi_capture");
#endif
}

// ---- telemetry --------------------------------------------------------------------------------------------------
#if VI_HW_PROBE_HAVE_TELEMETRY
Value sources_json(const std::vector<telemetry::SourceInfo>& infos, Value& igcl) {
  Value a = Value::array();
  for (const telemetry::SourceInfo& s : infos) {
    Value v = Value::object();
    v["kind"] = telemetry::to_string(s.kind);
    v["available"] = s.available;
    v["reason"] = s.reason;
    v["version"] = s.version;
    v["hz"] = s.hz;
    v["channels"] = static_cast<uint64_t>(s.channels.size());
    v["meta"] = s.meta.is_null() ? Value::object() : s.meta.clone();
    if (s.kind == telemetry::SourceKind::Igcl) {
      // IGCL capability counts (measured on this machine with ControlLib 1.2.291.0: 0 temperature sensors and 0 power
      // domains). null = the source did not report the count (unavailable, or the enumeration failed).
      igcl["available"] = s.available;
      const Value* t = s.meta.find("temperature_sensors");
      const Value* p = s.meta.find("power_domains");
      igcl["temperature_sensors"] = t ? t->clone() : Value(nullptr);
      igcl["power_domains"] = p ? p->clone() : Value(nullptr);
      igcl["version"] = s.version;
    }
    a.push(std::move(v));
  }
  return a;
}
#endif

Value probe_telemetry() {
#if VI_HW_PROBE_HAVE_TELEMETRY
  Value v = Value::object();
  std::string desc;
  const std::optional<telemetry::Luid> luid = telemetry::default_adapter_luid(&desc);
  Value ad = Value::object();
  ad["luid"] = luid ? Value(telemetry::to_string(*luid)) : Value(nullptr);
  ad["description"] = desc;
  v["adapter"] = ad;

  // probe_sources: every enabled source is opened and closed once on this thread; no sampling thread runs.
  telemetry::SamplerConfig cfg;
  cfg.adapter_luid = luid;
  Value igcl = Value::object();
  igcl["available"] = false;
  igcl["temperature_sensors"] = nullptr;
  igcl["power_domains"] = nullptr;
  igcl["version"] = "";
  v["sources"] = sources_json(telemetry::probe_sources(cfg), igcl);
  v["igcl"] = igcl;

  if (!luid) {
    v["status"] = kStatusError;
    v["error"] = "DXGI enumerates no hardware adapter: no environment fingerprint";
    return v;
  }
  // The Defender CPU-time window (2 s) measures background noise during a run, not a machine fact: skipped here.
  telemetry::EnvironmentOptions eo;
  eo.measure_defender = false;
  v["environment"] = telemetry::query_environment(*luid, eo).to_json();
  v["status"] = kStatusOk;
  return v;
#else
  return absent("vi_telemetry");
#endif
}

// ---- procctl ----------------------------------------------------------------------------------------------------
Value probe_procctl() {
#if VI_HW_PROBE_HAVE_PROCCTL
  Value v = Value::object();
  const auto id = procctl::identify(GetCurrentProcessId());
  if (!id) {
    v["status"] = kStatusError;
    v["error"] = "identify(self): " + procctl::to_string(id.error());
    return v;
  }
  v["process"] = procctl::to_json(*id);  // pid, image file name, create time (never the image path)

  // Read-back of this process's knobs through a T1 handle (priority class, default CPU sets, power throttling,
  // memory priority). A field that could not be read is absent and listed under "errors".
  const auto st = procctl::query_state(*id);
  if (st) {
    v["state"] = procctl::to_json(*st);
  } else {
    Value e = Value::object();
    e["error"] = procctl::to_string(st.error());
    v["state"] = e;
  }

  // GetSystemCpuSetInformation flags through a T1 handle on this process.
  const auto gm = procctl::query_game_mode(*id);
  Value cs = Value::object();
  cs["total"] = static_cast<uint64_t>(runtime::system_topology().cpu_sets.size());
  if (gm) {
    v["game_mode"] = procctl::to_json(*gm);
    cs["allocated"] = static_cast<uint64_t>(gm->allocated_cpu_sets.size());
    cs["allocated_to_this_process"] = static_cast<uint64_t>(gm->allocated_to_target_cpu_sets.size());
  } else {
    Value e = Value::object();
    e["error"] = procctl::to_string(gm.error());
    v["game_mode"] = e;
    cs["allocated"] = nullptr;
    cs["allocated_to_this_process"] = nullptr;
  }
  v["cpu_sets"] = cs;
  v["status"] = (st && gm) ? kStatusOk : kStatusError;
  if (!st || !gm) v["error"] = "query_state or query_game_mode failed (see state / game_mode)";
  return v;
#else
  return absent("vi_procctl");
#endif
}

// ---- summary ----------------------------------------------------------------------------------------------------
const Value* at(const Value& root, std::initializer_list<const char*> path) {
  const Value* cur = &root;
  for (const char* k : path) {
    cur = cur->find(k);
    if (!cur) return nullptr;
  }
  return cur;
}

Value copy_or_null(const Value& root, std::initializer_list<const char*> path) {
  const Value* v = at(root, path);
  return v ? v->clone() : Value(nullptr);
}

// The headline facts, flattened for docs/HARDWARE_PROFILE.md. Every key is always present; null = not measured
// in this run (component absent, section error, or the probe could not decide).
Value build_summary(const Value& p1) {
  Value s = Value::object();
  s["capture_privilege"] = copy_or_null(p1, {"capture", "privilege", "level"});
  s["perf_log_users_member"] = copy_or_null(p1, {"capture", "privilege", "perf_log_users_member"});

  Value displays_attached(nullptr), primary_hz(nullptr), other_hz(nullptr);
  if (const Value* d = at(p1, {"telemetry", "environment", "displays"}); d && d->as_array()) {
    displays_attached = static_cast<uint64_t>(d->as_array()->size());
    other_hz = Value::array();
    for (const Value& m : *d->as_array()) {
      const Value* prim = m.find("primary");
      const Value* hz = m.find("refresh_hz");
      if (!hz) continue;
      if (prim && prim->as_bool().value_or(false)) primary_hz = hz->clone();
      else other_hz.push(hz->clone());
    }
  }
  s["displays_attached"] = displays_attached;
  s["primary_refresh_hz"] = primary_hz;
  s["other_display_refresh_hz"] = other_hz;
  s["hags_supported"] = copy_or_null(p1, {"telemetry", "environment", "hags", "supported"});
  s["hags_enabled"] = copy_or_null(p1, {"telemetry", "environment", "hags", "enabled"});
  s["umd_version"] = copy_or_null(p1, {"telemetry", "environment", "umd_version"});
  s["os_version"] = copy_or_null(p1, {"telemetry", "environment", "os", "version"});
  s["igcl_available"] = copy_or_null(p1, {"telemetry", "igcl", "available"});
  s["igcl_temperature_sensors"] = copy_or_null(p1, {"telemetry", "igcl", "temperature_sensors"});
  s["igcl_power_domains"] = copy_or_null(p1, {"telemetry", "igcl", "power_domains"});
  s["cpu_sets_total"] = copy_or_null(p1, {"procctl", "cpu_sets", "total"});
  s["cpu_sets_allocated"] = copy_or_null(p1, {"procctl", "cpu_sets", "allocated"});
  s["graphics_tools_present"] = copy_or_null(p1, {"graphics_tools", "present"});
  s["wave_lane_count_min"] = copy_or_null(p1, {"d3d12_wave", "wave_lane_count_min"});
  s["wave_lane_count_max"] = copy_or_null(p1, {"d3d12_wave", "wave_lane_count_max"});
  s["default_wave_lane_counts"] = copy_or_null(p1, {"d3d12_wave", "shaders", "wave_lanes_cs", "observed_lane_counts"});
  s["wave32_attribute_accepted"] = copy_or_null(p1, {"d3d12_wave", "wave32_accepted"});
  s["wave32_attribute_honoured"] = copy_or_null(p1, {"d3d12_wave", "wave32_honoured"});
  s["max_groupshared_cs_bytes"] = copy_or_null(p1, {"groupshared", "max_groupshared_cs_bytes"});
  s["groupshared_largest_verified_bytes"] = copy_or_null(p1, {"groupshared", "largest_verified_bytes"});
  s["groupshared_round_trip_64k"] = copy_or_null(p1, {"groupshared", "round_trip_64k"});
  s["f32_denorm_preserve_mode"] = copy_or_null(p1, {"float_probes", "f32_denormals", "preserve", "verdict"});
  s["f32_denorm_ftz_mode"] = copy_or_null(p1, {"float_probes", "f32_denormals", "ftz", "verdict"});
  s["f16_native_ops"] = copy_or_null(p1, {"float_probes", "f16_nan", "native_16bit_shader_ops"});
  s["f16_nan_add_propagates"] = copy_or_null(p1, {"float_probes", "f16_nan", "observations", "nan_add_propagates"});
  s["f16_min_max_return_non_nan"] =
      copy_or_null(p1, {"float_probes", "f16_nan", "observations", "min_max_return_non_nan_operand"});
  return s;
}

}  // namespace

Value probe_phase1() {
  Value p1 = Value::object();
  p1["schema"] = kPhase1Schema;
  Value linked = Value::object();
  linked["capture"] = VI_HW_PROBE_HAVE_CAPTURE != 0;
  linked["telemetry"] = VI_HW_PROBE_HAVE_TELEMETRY != 0;
  linked["procctl"] = VI_HW_PROBE_HAVE_PROCCTL != 0;
  p1["components_linked"] = linked;
  p1["capture"] = guarded("capture", probe_capture);
  p1["telemetry"] = guarded("telemetry", probe_telemetry);
  p1["procctl"] = guarded("procctl", probe_procctl);

  // probe_phase1_gpu never throws; its four sections are copied in a fixed order.
  Value gpu = probe_phase1_gpu();
  for (const char* k : {"d3d12_wave", "groupshared", "float_probes", "graphics_tools"}) {
    const Value* s = gpu.find(k);
    if (s) {
      p1[k] = *s;
    } else {
      Value e = Value::object();
      e["status"] = kStatusError;
      e["error"] = "section missing from the D3D12 probe";
      p1[k] = e;
    }
  }
  p1["summary"] = build_summary(p1);
  return p1;
}

}  // namespace vi::hw_probe
