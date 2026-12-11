#!/usr/bin/env python3
"""Render config/hardware_profile.json -> docs/HARDWARE_PROFILE.md (deterministic, no network).

Layout: a curated "Key facts" table (looked up by candidate key paths so it survives small schema
changes) followed by an exhaustive generic rendering of every section, so nothing measured is
hidden. Values are printed verbatim from the JSON — this script never invents or rounds facts
beyond display formatting.

Phase 1 (hw_probe_p1): when the profile has a "phase1" object (hw_probe --only phase1, or a full
run), its headline facts join the key-facts table and a "Phase 1 probe" section renders the
displays, wave-size, groupshared and float observations; a profile without "phase1" gets neither.
PHASE1_* below is the phase1 schema: the ctest hw_probe_phase1_smoke (phase1_smoke.py) and
tests/python/test_hw_probe_phase1.py both validate against it.

    render_profile.py [--profile config/hardware_profile.json] [--out docs/HARDWARE_PROFILE.md]
    render_profile.py --profile <json> --check-phase1     # validate the phase1 keys only, write nothing
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# ---------------------------------------------------------------------------------------------- phase1 schema
# Mirrors tools/hw_probe/phase1.h / phase1.cpp / phase1_gpu.cpp. Dotted paths are required when the
# section's status is "ok"; a section whose optional library was not linked must say "component absent".
PHASE1_SCHEMA_ID = "studious-palm-tree/hw_probe_phase1/1"
STATUS_OK, STATUS_ABSENT, STATUS_ERROR = "ok", "component absent", "error"
PHASE1_COMPONENTS = ("capture", "telemetry", "procctl")
_KERNEL = ("pso_hresult", "pso_created", "executed")
_WAVE_SHADER = ("profile", "attribute", "threads", *_KERNEL, "observed_lane_counts", "lane_count_histogram",
                "unwritten_threads", "lane_indices_valid")
_DENORM = ("dxc_option", *_KERNEL, "results", "verdict")
PHASE1_SECTIONS: dict[str, tuple[str | None, tuple[str, ...]]] = {
    # section: (optional component that provides it or None, required dotted paths when status == "ok")
    "capture": ("capture", (
        "privilege.level", "privilege.elevated", "privilege.perf_log_users_member", "privilege.admin_deny_only",
        "privilege.query_error", "privilege.owner_action", "presentmon_available", "presentmon_commit",
        "etw_session_started")),
    "telemetry": ("telemetry", (
        "adapter.luid", "adapter.description", "sources", "igcl.available", "igcl.temperature_sensors",
        "igcl.power_domains", "igcl.version", "environment.adapter_luid", "environment.umd_version",
        "environment.hags.supported", "environment.hags.enabled", "environment.os.version",
        "environment.displays")),
    "procctl": ("procctl", (
        "process.pid", "process.image", "process.create_time", "state", "game_mode", "cpu_sets.total",
        "cpu_sets.allocated", "cpu_sets.allocated_to_this_process")),
    "d3d12_wave": (None, (
        "adapter", "wave_ops", "wave_lane_count_min", "wave_lane_count_max",
        *(f"shaders.wave_lanes_cs.{k}" for k in _WAVE_SHADER), *(f"shaders.wave32_cs.{k}" for k in _WAVE_SHADER),
        "wave32_accepted", "wave32_honoured")),
    "groupshared": (None, (
        "variable_groupshared_limits", "max_groupshared_cs_bytes", "highest_shader_model", "sm_6_10_reported",
        "attempt_condition_met", "variants", "round_trip_64k", "largest_verified_bytes")),
    "float_probes": (None, (
        *(f"f32_denormals.preserve.{k}" for k in _DENORM), *(f"f32_denormals.ftz.{k}" for k in _DENORM),
        "f16_nan.dxc_option", "f16_nan.native_16bit_shader_ops", "f16_nan.result", *(f"f16_nan.{k}" for k in _KERNEL),
        "f16_nan.results", "f16_nan.observations")),
    "graphics_tools": (None, (
        "present", "d3d12_debug_interface_hresult", "sdk_component_missing", "dxgi_debug_factory_hresult",
        "method")),
}
PHASE1_VARIANT_KEYS = ("shader", "profile", "group_shared_limit", "result")
PHASE1_GROUPSHARED_VARIANTS = ("gs_64k_cs", "gs_48k_cs", "gs_40k_cs")
PHASE1_SUMMARY_KEYS = (
    "capture_privilege", "perf_log_users_member", "displays_attached", "primary_refresh_hz",
    "other_display_refresh_hz", "hags_supported", "hags_enabled", "umd_version", "os_version", "igcl_available",
    "igcl_temperature_sensors", "igcl_power_domains", "cpu_sets_total", "cpu_sets_allocated",
    "graphics_tools_present", "wave_lane_count_min", "wave_lane_count_max", "default_wave_lane_counts",
    "wave32_attribute_accepted", "wave32_attribute_honoured", "max_groupshared_cs_bytes",
    "groupshared_largest_verified_bytes", "groupshared_round_trip_64k", "f32_denorm_preserve_mode",
    "f32_denorm_ftz_mode", "f16_native_ops", "f16_nan_add_propagates", "f16_min_max_return_non_nan")

_MISSING = object()


def _get(d, dotted: str):
    """Exact (case-sensitive) dotted-path lookup; _MISSING when any component is absent."""
    cur = d
    for part in dotted.split("."):
        if not isinstance(cur, dict) or part not in cur:
            return _MISSING
        cur = cur[part]
    return cur


def validate_phase1(p1, require_ok: bool = True) -> list[str]:
    """Problems with a "phase1" object (empty list = every key present).

    require_ok: every section must be "ok" (or "component absent" for a component that was not linked); with
    require_ok=False an "error" section only needs its "error" message.
    """
    if not isinstance(p1, dict):
        return ["phase1: not an object"]
    probs: list[str] = []
    if p1.get("schema") != PHASE1_SCHEMA_ID:
        probs.append(f"phase1.schema: expected {PHASE1_SCHEMA_ID!r}, got {p1.get('schema')!r}")
    linked = p1.get("components_linked")
    if not isinstance(linked, dict) or any(not isinstance(linked.get(c), bool) for c in PHASE1_COMPONENTS):
        probs.append("phase1.components_linked: needs a bool for each of " + ", ".join(PHASE1_COMPONENTS))
        linked = {}
    for name, (comp, paths) in PHASE1_SECTIONS.items():
        sec = p1.get(name)
        if not isinstance(sec, dict):
            probs.append(f"phase1.{name}: missing")
            continue
        status = sec.get("status")
        if comp is not None and linked.get(comp) is False:
            if status != STATUS_ABSENT:
                probs.append(f"phase1.{name}.status: vi_{comp} not linked, expected {STATUS_ABSENT!r}, got {status!r}")
            continue
        if status == STATUS_ERROR:
            if require_ok or not isinstance(sec.get("error"), str):
                probs.append(f"phase1.{name}: status 'error': {sec.get('error')!r}")
            continue
        if status != STATUS_OK:
            probs.append(f"phase1.{name}.status: expected {STATUS_OK!r}, got {status!r}")
            continue
        probs.extend(f"phase1.{name}.{p}: missing" for p in paths if _get(sec, p) is _MISSING)
    gs = p1.get("groupshared")
    if isinstance(gs, dict) and gs.get("status") == STATUS_OK and isinstance(gs.get("variants"), list):
        shaders = [v.get("shader") for v in gs["variants"] if isinstance(v, dict)]
        if shaders != list(PHASE1_GROUPSHARED_VARIANTS):
            probs.append(f"phase1.groupshared.variants: expected {list(PHASE1_GROUPSHARED_VARIANTS)}, got {shaders}")
        for i, v in enumerate(gs["variants"]):
            probs.extend(f"phase1.groupshared.variants.{i}.{k}: missing"
                         for k in PHASE1_VARIANT_KEYS if not isinstance(v, dict) or k not in v)
    summary = p1.get("summary")
    if not isinstance(summary, dict):
        probs.append("phase1.summary: missing")
    else:
        probs.extend(f"phase1.summary.{k}: missing" for k in PHASE1_SUMMARY_KEYS if k not in summary)
    return probs


def dig(d, *paths):
    """Return the first value found among dotted key paths (case-insensitive), else None."""
    for path in paths:
        cur = d
        ok = True
        for part in path.split("."):
            if isinstance(cur, dict):
                key = next((k for k in cur if k.lower() == part.lower()), None)
                if key is None:
                    ok = False
                    break
                cur = cur[key]
            elif isinstance(cur, list) and part.isdigit() and int(part) < len(cur):
                cur = cur[int(part)]
            else:
                ok = False
                break
        if ok:
            return cur
    return None


def fmt(v) -> str:
    if v is None:
        return "—"
    if isinstance(v, bool):
        return "yes" if v else "no"
    if isinstance(v, float):
        return f"{v:.4g}"
    if isinstance(v, (list, dict)):
        s = json.dumps(v, separators=(",", ":"))
        return s if len(s) <= 160 else s[:157] + "..."
    return str(v).replace("|", "/").replace("\r\n", " ").replace("\n", " ").replace("\r", " ")


def render_generic(name: str, v, depth: int, out: list[str]) -> None:
    h = "#" * min(depth + 2, 6)
    if isinstance(v, dict):
        scalars = {k: x for k, x in v.items() if not isinstance(x, (dict, list))}
        nested = {k: x for k, x in v.items() if isinstance(x, (dict, list))}
        out.append(f"\n{h} {name}\n")
        if scalars:
            out.append("| Key | Value |\n|---|---|")
            out.extend(f"| `{k}` | {fmt(x)} |" for k, x in scalars.items())
        for k, x in nested.items():
            render_generic(f"{name}.{k}", x, depth + 1, out)
    elif isinstance(v, list):
        out.append(f"\n{h} {name} ({len(v)} entries)\n")
        if v and all(isinstance(e, dict) for e in v):
            cols: list[str] = []
            for e in v:
                for k, x in e.items():
                    if k not in cols and not isinstance(x, (dict, list)):
                        cols.append(k)
            cols = cols[:10]
            if cols:
                out.append("| " + " | ".join(cols) + " |\n|" + "---|" * len(cols))
                out.extend("| " + " | ".join(fmt(e.get(c)) for c in cols) + " |" for e in v[:64])
                if len(v) > 64:
                    out.append(f"\n_({len(v) - 64} more entries in JSON)_")
        else:
            out.append(", ".join(fmt(e) for e in v[:200]))
    else:
        out.append(f"- **{name}**: {fmt(v)}")


KEY_FACTS = [
    ("CPU", ["cpu.cpuid.brand"]),
    ("CPUID signature", ["cpu.cpuid.signature"]),
    ("Hybrid CPU", ["cpu.topology.hybrid"]),
    ("Logical processors", ["cpu.topology.logical_processors"]),
    ("OS-enabled AVX state", ["cpu.cpuid.os_avx"]),
    ("OS AVX-512 state enabled", ["cpu.cpuid.os_avx512"]),
    ("Physical memory (bytes)", ["cpu.memory.total_phys"]),
    ("Memory load during probe (%)", ["cpu.memory.memory_load_percent"]),
    ("Effective power mode", ["cpu.power.effective_power_mode"]),
    ("Power-mode overlay (AC / DC)", ["host_environment.power.power_mode_overlay"]),
    ("GPU", ["gpu.adapter.name"]),
    ("GPU driver (UMD)", ["gpu.adapter.umd_version"]),
    ("D3D12Core in use", ["gpu.runtime.d3d12core_file_version"]),
    ("Agility runtime exe-local", ["gpu.runtime.agility_exe_local_loaded"]),
    ("Max feature level", ["gpu.caps.max_feature_level", "gpu.device_feature_level"]),
    ("Highest shader model (verified by execution)", ["gpu.shader_model_verification.highest_verified_by_execution"]),
    ("UMA", ["gpu.uma_strategy.uma"]),
    ("Cache-coherent UMA", ["gpu.uma_strategy.cache_coherent_uma"]),
    ("UMA allocator strategy", ["gpu.uma_strategy.strategy"]),
    ("Measured FP32 TFLOPS (best)", ["gpu.microbench.fp32_fma.best_tflops"]),
    ("Measured FP32 TFLOPS median", ["gpu.microbench.fp32_fma.median_tflops"]),
    ("GPU compute copy GB/s (best, copied bytes)", ["gpu.microbench.copy_compute.best_GBps"]),
    ("GPU compute copy traffic GB/s (read+write)", ["gpu.microbench.copy_compute.best_traffic_GBps"]),
    ("Copy engine GB/s (best)", ["gpu.microbench.copy_engine.best_GBps"]),
    ("XeSS available", ["gpu_ext.xess.available"]),
    ("DirectStorage available", ["gpu_ext.directstorage.available"]),
    ("NPU found (DXCore)", ["gpu_ext.npu.npu_found"]),
    ("Tearing (VRR) supported", ["gpu_ext.frame_pacing.tearing_supported"]),
    ("OS", ["host_environment.os.Caption"]),
    ("OS build", ["host_environment.os.BuildNumber"]),
    ("BIOS", ["host_environment.bios.SMBIOSBIOSVersion"]),
]


# Added to the key-facts table only when the profile has a "phase1" object (phase1.summary keys).
PHASE1_KEY_FACTS = [
    ("Displays attached (phase1)", "displays_attached"),
    ("Primary display refresh, Hz (phase1)", "primary_refresh_hz"),
    ("HAGS enabled (phase1)", "hags_enabled"),
    ("ETW capture privilege (phase1)", "capture_privilege"),
    ("Graphics Tools / D3D12 debug layer (phase1)", "graphics_tools_present"),
    ("[WaveSize(32)] honoured (phase1)", "wave32_attribute_honoured"),
    ("Largest groupshared round trip, bytes (phase1)", "groupshared_largest_verified_bytes"),
]

# "Phase 1 probe" facts table: (label, phase1.summary key or tuple of keys joined with " / ").
PHASE1_FACTS = [
    ("Displays attached", "displays_attached"),
    ("Primary display refresh (Hz, EnumDisplaySettingsW)", "primary_refresh_hz"),
    ("Other displays refresh (Hz)", "other_display_refresh_hz"),
    ("HAGS supported / enabled", ("hags_supported", "hags_enabled")),
    ("GPU driver (UMD)", "umd_version"),
    ("OS version", "os_version"),
    ("ETW capture privilege", "capture_privilege"),
    ("Performance Log Users member", "perf_log_users_member"),
    ("Graphics Tools (D3D12 debug layer) installed", "graphics_tools_present"),
    ("IGCL available", "igcl_available"),
    ("IGCL temperature sensors / power domains", ("igcl_temperature_sensors", "igcl_power_domains")),
    ("CPU sets total / allocated", ("cpu_sets_total", "cpu_sets_allocated")),
    ("Wave lane count min / max (caps)", ("wave_lane_count_min", "wave_lane_count_max")),
    ("Wave lane counts observed without an attribute", "default_wave_lane_counts"),
    ("[WaveSize(32)] accepted / honoured", ("wave32_attribute_accepted", "wave32_attribute_honoured")),
    ("Max groupshared per CS group (bytes, caps)", "max_groupshared_cs_bytes"),
    ("Largest groupshared round trip verified (bytes)", "groupshared_largest_verified_bytes"),
    ("64 KiB groupshared round trip", "groupshared_round_trip_64k"),
    ("f32 denormals with -denorm preserve / ftz", ("f32_denorm_preserve_mode", "f32_denorm_ftz_mode")),
    ("Native 16-bit shader ops", "f16_native_ops"),
    ("f16: NaN + 1 is NaN", "f16_nan_add_propagates"),
    ("f16: min/max return the non-NaN operand", "f16_min_max_return_non_nan"),
]


def _cell(summary: dict, key) -> str:
    if isinstance(key, tuple):
        return " / ".join(fmt(summary.get(k)) for k in key)
    return fmt(summary.get(key))


def render_phase1(p1: dict, out: list[str]) -> None:
    """Curated "Phase 1 probe" section (the full phase1 object is also rendered generically later)."""
    summary = p1.get("summary") if isinstance(p1.get("summary"), dict) else {}
    out.append("\n## Phase 1 probe")
    out.append("")
    out.append("Measured by `hw_probe --only phase1` (or a full run): privilege state, telemetry sources, process "
               "knobs and D3D12 observations. Observations are recorded, not asserted.")
    out.append("")
    out.append("| Fact | Value |\n|---|---|")
    out.extend(f"| {label} | {_cell(summary, key)} |" for label, key in PHASE1_FACTS)
    statuses = [(name, p1[name].get("status") if isinstance(p1.get(name), dict) else None)
                for name in PHASE1_SECTIONS]
    out.append("\n### Phase 1 sections\n")
    out.append("| Section | Status |\n|---|---|")
    out.extend(f"| `{name}` | {fmt(st)} |" for name, st in statuses)

    displays = _get(p1, "telemetry.environment.displays")
    if isinstance(displays, list) and displays:
        out.append("\n### Displays\n")
        out.append("| Device | Primary | Mode | Refresh (Hz) |\n|---|---|---|---|")
        for d in displays:
            if isinstance(d, dict):
                mode = f"{fmt(d.get('width'))}x{fmt(d.get('height'))}x{fmt(d.get('bits_per_pixel'))}"
                out.append(f"| `{fmt(d.get('device'))}` | {fmt(d.get('primary'))} | {mode} | {fmt(d.get('refresh_hz'))} |")

    shaders = _get(p1, "d3d12_wave.shaders")
    if isinstance(shaders, dict):
        out.append("\n### Wave size (cs_6_6, WaveGetLaneCount per lane)\n")
        out.append("| Shader | Attribute | PSO | Lane counts observed | Threads per lane count |\n|---|---|---|---|---|")
        for name, s in shaders.items():
            if isinstance(s, dict):
                out.append(f"| `{name}` | {fmt(s.get('attribute') or 'none')} | {fmt(s.get('pso_hresult'))} | "
                           f"{fmt(s.get('observed_lane_counts'))} | {fmt(s.get('lane_count_histogram'))} |")

    variants = _get(p1, "groupshared.variants")
    if isinstance(variants, list):
        out.append("\n### Variable groupshared (cs_6_10, [GroupSharedLimit])\n")
        out.append("| Shader | Bytes | Result | PSO |\n|---|---|---|---|")
        for v in variants:
            if isinstance(v, dict):
                out.append(f"| `{fmt(v.get('shader'))}` | {fmt(v.get('group_shared_limit'))} | {fmt(v.get('result'))} | "
                           f"{fmt(v.get('pso_hresult'))} |")

    dn = _get(p1, "float_probes.f32_denormals")
    if isinstance(dn, dict):
        modes = [m for m in ("preserve", "ftz") if isinstance(dn.get(m), dict)]
        items: list[str] = []
        for m in modes:
            for k in (dn[m].get("results") or {}):
                if k not in items:
                    items.append(k)
        if modes and items:
            out.append("\n### f32 denormals (result bits / class)\n")
            out.append("| Operation | " + " | ".join(f"-denorm {m}" for m in modes) + " |\n|---|" + "---|" * len(modes))
            for k in items:
                cells = []
                for m in modes:
                    r = (dn[m].get("results") or {}).get(k)
                    cells.append(f"{fmt(r.get('bits'))} {fmt(r.get('class'))}" if isinstance(r, dict) else fmt(None))
                out.append(f"| `{k}` | " + " | ".join(cells) + " |")

    f16 = _get(p1, "float_probes.f16_nan.results")
    if isinstance(f16, dict) and f16:
        out.append("\n### f16 NaN propagation (result bits)\n")
        out.append("| Operation | Result |\n|---|---|")
        out.extend(f"| `{k}` | {fmt(v)} |" for k, v in f16.items())


def render(prof: dict) -> str:
    """The whole HARDWARE_PROFILE.md text (deterministic: depends only on `prof`)."""
    # The model name is the measured Win32_ComputerSystem.SystemFamily when host_inventory recorded it.
    family = dig(prof, "host_environment.system.SystemFamily")
    model = family.strip() if isinstance(family, str) and family.strip() else "Yoga Slim 7"
    out = [f"# HARDWARE PROFILE — Lenovo {fmt(model)} (Core Ultra 7 258V / Arc 140V)",
           "",
           f"Generated from `config/hardware_profile.json` (schema `{prof.get('schema', '?')}`, "
           f"probe run {prof.get('generated_utc', '?')}, benchmarks {'on' if prof.get('benchmarks_run') else 'off'}).",
           "All values are measured on this machine unless the key name says `theoretical`. Regenerate:",
           "`build/release/bin/hw_probe.exe && .venv/Scripts/python.exe -I tools/hw_probe/host_inventory.py && "
           ".venv/Scripts/python.exe -I tools/hw_probe/render_profile.py`",
           "",
           "## Key facts", "", "| Fact | Value |", "|---|---|"]
    partial = prof.get("partial_updates")
    if isinstance(partial, dict) and partial:
        # `hw_probe --only <section>` merged into an existing profile: say which sections are newer.
        out[5:5] = ["", "Sections re-probed later with `hw_probe --only`: " + ", ".join(
            f"`{k}` ({fmt((v or {}).get('generated_utc') if isinstance(v, dict) else None)})"
            for k, v in partial.items()) + "."]
    for label, paths in KEY_FACTS:
        out.append(f"| {label} | {fmt(dig(prof, *paths))} |")
    p1 = prof.get("phase1")
    if isinstance(p1, dict):
        summary = p1.get("summary") if isinstance(p1.get("summary"), dict) else {}
        out.extend(f"| {label} | {fmt(summary.get(key))} |" for label, key in PHASE1_KEY_FACTS)
        render_phase1(p1, out)
    out.append("\n## Full measured profile")
    for section in ("cpu", "gpu", "gpu_ext", "phase1", "host_environment"):
        if section in prof:
            render_generic(section, prof[section], 0, out)
    return "\n".join(out) + "\n"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--profile", default=str(ROOT / "config" / "hardware_profile.json"))
    ap.add_argument("--out", default=str(ROOT / "docs" / "HARDWARE_PROFILE.md"))
    ap.add_argument("--check-phase1", action="store_true",
                    help="validate the profile's phase1 object against the schema and write nothing")
    a = ap.parse_args()
    prof = json.loads(Path(a.profile).read_text(encoding="utf-8"))
    if a.check_phase1:
        probs = validate_phase1(prof.get("phase1")) if isinstance(prof, dict) else ["profile: not an object"]
        for p in probs:
            print(f"[render_profile] {p}", file=sys.stderr)
        print(f"[render_profile] phase1: {'OK' if not probs else f'{len(probs)} problem(s)'}")
        return 0 if not probs else 1
    Path(a.out).write_text(render(prof), encoding="utf-8", newline="\n")  # LF, as .gitattributes stores it
    print(f"[render_profile] wrote {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
