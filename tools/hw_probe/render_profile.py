#!/usr/bin/env python3
"""Render config/hardware_profile.json -> docs/HARDWARE_PROFILE.md (deterministic, no network).

Layout: a curated "Key facts" table (looked up by candidate key paths so it survives small schema
changes) followed by an exhaustive generic rendering of every section, so nothing measured is
hidden. Values are printed verbatim from the JSON — this script never invents or rounds facts
beyond display formatting.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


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
    return str(v).replace("|", "/").replace("\n", " ")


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


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--profile", default=str(ROOT / "config" / "hardware_profile.json"))
    ap.add_argument("--out", default=str(ROOT / "docs" / "HARDWARE_PROFILE.md"))
    a = ap.parse_args()
    prof = json.loads(Path(a.profile).read_text(encoding="utf-8"))
    out = ["# HARDWARE PROFILE — Lenovo Yoga Slim 7i 14ILL10 (Core Ultra 7 258V / Arc 140V)",
           "",
           f"Generated from `config/hardware_profile.json` (schema `{prof.get('schema', '?')}`, "
           f"probe run {prof.get('generated_utc', '?')}, benchmarks {'on' if prof.get('benchmarks_run') else 'off'}).",
           "All values are measured on this machine unless the key name says `theoretical`. Regenerate:",
           "`build/release/bin/hw_probe.exe && .venv/Scripts/python.exe -I tools/hw_probe/host_inventory.py && "
           ".venv/Scripts/python.exe -I tools/hw_probe/render_profile.py`",
           "",
           "## Key facts", "", "| Fact | Value |", "|---|---|"]
    for label, paths in KEY_FACTS:
        out.append(f"| {label} | {fmt(dig(prof, *paths))} |")
    out.append("\n## Full measured profile")
    for section in ("cpu", "gpu", "gpu_ext", "host_environment"):
        if section in prof:
            render_generic(section, prof[section], 0, out)
    Path(a.out).write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"[render_profile] wrote {a.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
