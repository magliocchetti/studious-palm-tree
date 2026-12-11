#!/usr/bin/env python3
"""ctest hw_probe_phase1_smoke: run `hw_probe --only phase1 --no-bench --out <json>`, then require exit code 0
and every key of the phase1 schema (render_profile.PHASE1_*), and check the phase1 section renders
deterministically. Correctness only: nothing here looks at timing.

    phase1_smoke.py --exe <path to hw_probe.exe> --out <path to phase1.json>

The output file is deleted first, so the run never merges into a stale file (hw_probe --only merges into an
existing profile). Exit 0 = pass, 1 = fail.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def load_render_profile():
    # `python -I` does not put the script directory on sys.path: load the sibling module by path.
    spec = importlib.util.spec_from_file_location("vi_hw_probe_render_profile", HERE / "render_profile.py")
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--timeout", type=int, default=540)
    a = ap.parse_args()
    rp = load_render_profile()
    out = Path(a.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.unlink(missing_ok=True)

    cmd = [a.exe, "--only", "phase1", "--no-bench", "--out", str(out)]
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace",
                       timeout=a.timeout, check=False)
    log = (p.stdout + p.stderr).strip().splitlines()
    print("\n".join(log[-40:]))
    problems: list[str] = []
    if p.returncode != 0:
        problems.append(f"hw_probe exit code {p.returncode} (expected 0)")
    if not out.is_file():
        problems.append("hw_probe wrote no output file")
    else:
        prof = json.loads(out.read_text(encoding="utf-8"))
        if prof.get("schema") != "studious-palm-tree/hardware_profile/1":
            problems.append(f"schema: {prof.get('schema')!r}")
        for other in ("cpu", "gpu", "gpu_ext"):
            if other in prof:
                problems.append(f"--only phase1 also wrote section {other!r}")
        if prof.get("benchmarks_run") is not False:
            problems.append(f"benchmarks_run: {prof.get('benchmarks_run')!r} (a phase1-only run runs no benchmark)")
        problems.extend(rp.validate_phase1(prof.get("phase1"), require_ok=True))
        first, second = rp.render(prof), rp.render(prof)
        if first != second:
            problems.append("render_profile.render is not deterministic")
        if "## Phase 1 probe" not in first:
            problems.append("render_profile.render produced no 'Phase 1 probe' section")
        summary = (prof.get("phase1") or {}).get("summary")
        print("phase1.summary = " + json.dumps(summary, indent=1, sort_keys=False))
    for prob in problems:
        print(f"FAIL: {prob}")
    print("hw_probe_phase1_smoke: " + ("PASS" if not problems else f"FAIL ({len(problems)} problem(s))"))
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())
