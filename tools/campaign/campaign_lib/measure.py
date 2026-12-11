"""Measurements M1-M10 of docs/PHASE1_DESIGN.md "campaign", each built only from the existing tools in
build/release/bin (hw_probe, refrender, vi_tune, vi_telemetry_probe; live ETW capture through vi_tune's own capture
session, which starts after the launch and drains when the renderer exits) plus small read-only ctypes queries.

Common rules:
  * every windowed refrender run passes --no-activate (the campaign never takes the focus); runs that vi_tune launches
    use a copy of config/games/refrender.json whose launch arguments end with --no-activate (run dir games/), so
    vi_tune's foreground gate (src/tune/include/vi/tune/gates.h:11) fails every such run by design - the numbers are
    read from the run summaries all the same and the gate is reported;
  * children run with VI_DATA_DIR = <run>/data (src/core/include/vi/core/fs.h:27-31): refrender settings, vi_tune's
    undo journal and backups stay inside the run directory and never touch the owner's data directory;
  * paired designs (M2, M3) alternate the arm order per block (ABBA...) and report Hodges-Lehmann shifts of B - A
    with exact sign-flip intervals (stats.py).
"""
from __future__ import annotations

import csv
import json
import math
import re
import time
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable

from . import stats
from .records import Record, fmt, fmt_hl
from .runner import CommandResult, Runner

# ---- parameters ----------------------------------------------------------------------------------------------------

PARAMS: dict[str, dict[str, Any]] = {
    "full": {
        "window": (1280, 720),
        "M1": {"full_probe": True},
        "M2": {"blocks": 6, "frames": 2400, "warmup": 240, "settle_s": 10},
        "M3": {"blocks": 6, "seconds": 40, "settle_s": 5},
        "M4": {"runs": 6, "frames": 3600, "warmup": 60},
        "M5": {"frames": 1200, "warmup": 60},
        "M6": {"levels": [0, 64, 256], "reps": 2, "frames": 900, "warmup": 90, "settle_s": 5},
        "M7": {"power_frames": 300},
        "M8": {"frames": 600, "warmup": 60},
        "M10": {"reps": 6, "frames": 2400, "warmup": 240, "cooldown": 30, "knob": "max_frame_latency=1,2"},
    },
    "quick": {
        "window": (640, 360),
        "M1": {"full_probe": False},
        "M2": {"blocks": 2, "frames": 300, "warmup": 30, "settle_s": 1},
        "M3": {"blocks": 2, "seconds": 5, "settle_s": 1},
        "M4": {"runs": 2, "frames": 600, "warmup": 30},
        "M5": {"frames": 240, "warmup": 30},
        "M6": {"levels": [0, 256], "reps": 1, "frames": 240, "warmup": 30, "settle_s": 1},
        "M7": {"power_frames": 120},
        "M8": {"frames": 240, "warmup": 30},
        "M10": {"reps": 2, "frames": 300, "warmup": 30, "cooldown": 0, "knob": "max_frame_latency=1,2"},
    },
}

# Planning estimates in minutes (wall clock, including launches and settles); printed with the plan and the ETA.
ESTIMATE_MIN: dict[str, dict[str, float]] = {
    "full": {"M1": 4, "M2": 12, "M3": 9, "M4": 7, "M5": 1, "M6": 4, "M7": 1, "M8": 1.5, "M9": 0, "M10": 17},
    "quick": {"M1": 0.4, "M2": 1.0, "M3": 0.5, "M4": 0.6, "M5": 0.3, "M6": 0.4, "M7": 0.4, "M8": 0.5, "M9": 0,
              "M10": 1.5},
}

TITLES = {
    "M1": "Full hw_probe re-run (hardware profile; P-core vs LP-E FMA anomaly)",
    "M2": "Capture overhead: in-process only vs ETW capture on",
    "M3": "Telemetry overhead: EMI-only vs the full sampler",
    "M4": "Null-workload noise floor",
    "M5": "Frame-generation emission seen by ETW",
    "M6": "GPU energy cross-validation: RAPL PP1 vs IGCL",
    "M7": "procctl open questions (CPU sets, Game Mode, power-mode elevation)",
    "M8": "Environment: HAGS and refrender present modes",
    "M9": "GTA V Enhanced rehearsal (manual, OA-7)",
    "M10": "First real refrender sweep (smoothness objective)",
}
ALL_IDS = ["M1", "M2", "M3", "M4", "M5", "M6", "M7", "M8", "M9", "M10"]
REQUIRED_BINARIES = ["vi_tune.exe", "refrender.exe", "hw_probe.exe", "vi_telemetry_probe.exe"]
VI_TUNE_RUN_OK = (0, 8)  # 8 = every run invalid (vi_tune usage): expected here because of the foreground gate
POST_ROLL_FRAMES = 4      # refrender's CLI default (src/refrender/include/vi/refrender/renderer.h:34)


@dataclass
class Ctx:
    repo: Path
    bin_dir: Path
    run_dir: Path
    mode: str
    runner: Runner
    win: Any                      # winapi module or a test double
    log: Callable[[str], None]
    stop: Callable[[], bool]
    python: str
    allow_power_mode: bool = False
    quiet: bool = False
    doctor: dict | None = None
    sleep: Callable[[float], None] = time.sleep
    child_env: dict[str, str] = field(default_factory=dict)
    clock: Callable[[], float] = time.monotonic

    @property
    def p(self) -> dict[str, Any]:
        return PARAMS[self.mode]

    @property
    def data_dir(self) -> Path:
        return self.run_dir / "data"

    @property
    def games_dir(self) -> Path:
        return self.run_dir / "games"

    def exe(self, name: str) -> str:
        return str(self.bin_dir / name)

    @property
    def etw_ready(self) -> bool:
        return bool(self.doctor and (self.doctor.get("ready") or {}).get("etw"))

    def settle(self, seconds: float) -> None:
        end = self.clock() + seconds
        while self.clock() < end and not self.stop():
            self.sleep(min(0.5, max(0.0, end - self.clock())))


class Stopped(Exception):
    """Ctrl+C: stop after the current step."""


# ---- shared helpers ------------------------------------------------------------------------------------------------


def read_json(path: Path) -> dict | None:
    try:
        return json.loads(Path(path).read_text(encoding="utf-8-sig"))
    except (OSError, ValueError):
        return None


def read_csv(path: Path) -> list[dict]:
    try:
        with open(path, newline="", encoding="utf-8-sig") as f:
            return list(csv.DictReader(f))
    except OSError:
        return []


def dig(d: Any, *keys: str) -> Any:
    for k in keys:
        if not isinstance(d, dict):
            return None
        d = d.get(k)
    return d


def num(v: Any) -> float | None:
    return float(v) if isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v) else None


def scene(ctx: Ctx, **overrides: Any) -> dict:
    """The campaign's refrender scene (settings schema v1, `refrender --dump-settings-schema`): a moderate load in a
    small window at vsync 1, so a run takes about frames / 60 s on the 60 Hz primary panel."""
    w, h = ctx.p["window"]
    s = {"schema_version": 1, "output_mode": "windowed", "width": w, "height": h, "vsync": 1, "object_count": 5000,
         "shading_iterations": 16, "particle_count": 65536, "cpu_workers": 2, "cpu_sim_iterations": 500,
         "pm_markers": "on"}
    s.update(overrides)
    return s


def null_scene(ctx: Ctx) -> dict:
    # The refrender manifest's null workload (config/games/refrender.json: object_count 1, shading_iterations 0) with
    # the remaining load knobs at their minimum too.
    return scene(ctx, object_count=1, shading_iterations=0, particle_count=0, cpu_workers=0, cpu_sim_iterations=0)


def write_settings(path: Path, s: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(s, indent=2) + "\n", encoding="utf-8")


def write_campaign_manifest(ctx: Ctx) -> Path:
    """config/games/refrender.json with --no-activate appended to the bench launch arguments (same image, same CLI)."""
    src = read_json(ctx.repo / "config" / "games" / "refrender.json")
    if not src:
        raise RuntimeError("cannot read config/games/refrender.json")
    args = dig(src, "launch_modes", "bench", "args")
    if not isinstance(args, list):
        raise RuntimeError("config/games/refrender.json: unexpected launch_modes.bench.args")
    if "--no-activate" not in args:
        args.append("--no-activate")
    src.setdefault("notes", []).append("campaign copy: --no-activate appended (the campaign never takes the focus)")
    out = ctx.games_dir / "refrender.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(src, indent=2) + "\n", encoding="utf-8")
    return out


def check(ctx: Ctx) -> None:
    if ctx.stop():
        raise Stopped()


def inproc_metrics(run_dir: Path, qpf: int | None) -> dict:
    """App cadence and DXGI display metrics of one refrender frames_inproc.csv."""
    rows = read_csv(run_dir / "frames_inproc.csv")
    out: dict[str, Any] = {"frames": len(rows)}
    if not rows or not qpf:
        return out
    app = stats.app_cadence_ms(rows, qpf)
    disp = stats.display_intervals(rows, qpf)
    a = stats.frame_time_stats(app)
    out.update(app_intervals=len(app), app_avg_fps=a["avg_fps"], app_low_1pct_fps=a["low_1pct_fps"],
               app_low_1pct_sufficient=a["low_1pct_sufficient"], display_samples=disp["samples"],
               display_repeated_vblank_gaps=disp["gaps_with_repeated_vblank"])
    out["_app_ms"] = app
    out["_display_ms"] = disp["intervals_ms"]
    return out


def strip_private(d: dict) -> dict:
    return {k: v for k, v in d.items() if not k.startswith("_")}


def gate_failures(summary: dict | None) -> list[str]:
    fails = dig(summary, "gates", "failures") or []
    return sorted({str(f.get("gate")) for f in fails if isinstance(f, dict)})


def qpf_of(ctx: Ctx, refrender_summary: dict | None = None) -> int | None:
    v = dig(refrender_summary, "qpc_frequency") if refrender_summary else None
    return int(v) if isinstance(v, int) and v > 0 else ctx.win.qpc_frequency()


def vi_tune_run(ctx: Ctx, rec: Record, name: str, *, frames: int, warmup: int, capture: str,
                sets: list[str] | None = None, extra: list[str] | None = None) -> tuple[CommandResult, dict | None, Path]:
    out = rec.dir / name
    argv = [ctx.exe("vi_tune.exe"), "--games-dir", str(ctx.games_dir), "run", "refrender"]
    for s in sets or []:
        argv += ["--set", s]
    argv += ["--frames", str(frames), "--warmup", str(warmup), "--capture", capture, "--out", str(out), "--json"]
    argv += extra or []
    r = ctx.runner.run(argv, log_dir=rec.dir / "logs", name=name, timeout_s=900, env=ctx.child_env)
    rec.add_command(r)
    run_dir = out / "run_000"
    summary = read_json(run_dir / "summary.json")
    if summary is not None:
        rec.raw(run_dir / "summary.json")
    if (run_dir / "frames_inproc.csv").exists():
        rec.raw(run_dir / "frames_inproc.csv")
    return r, summary, run_dir


def refrender_direct(ctx: Ctx, rec: Record, name: str, settings: dict, *, frames: int, warmup: int) -> dict:
    """One windowed refrender run with --no-activate and its own settings file (no vi_tune in between)."""
    out = rec.dir / name
    sp = out / "settings.json"
    write_settings(sp, settings)
    rec.raw(sp)
    expect_s = 30.0 + (warmup + frames + POST_ROLL_FRAMES) / 30.0  # generous: start-up plus >= 30 fps
    argv = [ctx.exe("refrender.exe"), "--settings", str(sp), "--bench-frames", str(frames), "--warmup-frames",
            str(warmup), "--no-activate", "--out", str(out), "--max-seconds", str(int(4 * expect_s))]
    r = ctx.runner.run(argv, log_dir=rec.dir / "logs", name=name, timeout_s=6 * expect_s, env=ctx.child_env)
    rec.add_command(r)
    for f in ("summary.json", "frames_inproc.csv"):
        if (out / f).exists():
            rec.raw(out / f)
    return {"result": r, "dir": out, "summary": read_json(out / "summary.json")}


def etw_rows_in_ids(rows: list[dict], warmup: int, frames: int) -> list[dict]:
    """Rows of a capture frames.csv whose AppFrameId is one of the measured frame ids [warmup, warmup + frames)."""
    return [x for x in rows if (x.get("AppFrameId") or "").isdigit() and warmup <= int(x["AppFrameId"]) < warmup + frames]


def block_order(block: int) -> list[str]:
    """Counterbalanced arm order: A,B in even blocks, B,A in odd blocks."""
    return ["A", "B"] if block % 2 == 0 else ["B", "A"]


# ---- M1 ------------------------------------------------------------------------------------------------------------


def m1(ctx: Ctx, rec: Record) -> str:
    full = ctx.p["M1"]["full_probe"]
    rec.results["memory_at_start"] = ctx.win.memory_status()
    out = rec.dir / "hardware_profile.json"
    rec.dir.mkdir(parents=True, exist_ok=True)
    argv = [ctx.exe("hw_probe.exe"), "--out", str(out)] + ([] if full else ["--only", "cpu"])
    r = ctx.runner.run(argv, log_dir=rec.dir / "logs", name="hw_probe", timeout_s=3600, env=ctx.child_env)
    rec.add_command(r)
    prof = read_json(out)
    if r.exit_code != 0 or prof is None:
        rec.notes.append(f"hw_probe exit code {r.exit_code}; no profile written")
        return "failed"
    rec.raw(out)
    rec.results["scope"] = "full profile (cpu, gpu, gpu_ext, phase1 + host inventory)" if full else \
        "cpu section only (quick mode: hw_probe --only cpu)"
    rec.results["profile"] = rec.raw(out)
    fma = {}
    for c in dig(prof, "cpu", "bench", "classes") or []:
        if isinstance(c, dict) and c.get("class"):
            fma[str(c["class"])] = num(c.get("fma_gflops"))
    rec.results["fma_gflops"] = fma
    p, e = fma.get("performance"), fma.get("efficiency")
    rec.results["fma_p_over_e"] = (p / e) if p and e else None
    if p and e:
        rec.results["fma_inversion_reproduced"] = p < e
        rec.notes.append("the FMA anomaly in STATE.md reported P-core 47 vs LP-E 84 GFLOPS (single thread, AVX2 FMA); "
                         f"this run measured P {p:.1f} vs LP-E {e:.1f} GFLOPS (source: {rec.results['profile']})")
    if full:
        check(ctx)
        # --no-wsl: the campaign never starts wsl.exe (automated runs leave WSL as the owner set it; a running
        # WSL 2 VM is the owner's to shut down before a quiet run); the profile records the WSL list as "not probed".
        hi = ctx.runner.run([ctx.python, "-I", str(ctx.repo / "tools" / "hw_probe" / "host_inventory.py"),
                             "--no-wsl", "--profile", str(out)], log_dir=rec.dir / "logs", name="host_inventory",
                            timeout_s=900, env=ctx.child_env)
        rec.add_command(hi)
        md = rec.dir / "HARDWARE_PROFILE.md"
        rp = ctx.runner.run([ctx.python, "-I", str(ctx.repo / "tools" / "hw_probe" / "render_profile.py"),
                             "--profile", str(out), "--out", str(md)], log_dir=rec.dir / "logs", name="render_profile",
                            timeout_s=300, env=ctx.child_env)
        rec.add_command(rp)
        if hi.exit_code != 0 or rp.exit_code != 0 or not md.exists():
            rec.notes.append("host_inventory.py or render_profile.py failed: the profile is not publishable")
            return "failed"
        rec.results["rendered"] = rec.raw(md)
        prof = read_json(out) or prof
        rec.results["publishable_profile"] = True
    rec.results["sections"] = sorted(k for k in prof if isinstance(prof.get(k), dict))
    return "measured"


# ---- M2 ------------------------------------------------------------------------------------------------------------


def m2(ctx: Ctx, rec: Record) -> str:
    if not ctx.etw_ready:
        rec.notes.append("live ETW capture is not ready (vi_tune doctor: OA-4 / PresentMon): the B arm cannot run")
        return "skipped"
    q = ctx.p["M2"]
    write_settings(ctx.data_dir / "refrender" / "settings.json", scene(ctx))
    rec.results["design"] = (f"{q['blocks']} blocks, arm order alternating per block (A,B / B,A); A = vi_tune run "
                             "--capture inproc, B = vi_tune run --capture etw (vi_tune's in-process ETW session); "
                             f"{q['frames']} measured frames after {q['warmup']} warm-up frames each; B - A reported")
    blocks: list[dict] = []
    gates: Counter = Counter()
    for b in range(q["blocks"]):
        entry: dict[str, Any] = {"block": b, "order": block_order(b)}
        for arm in block_order(b):
            check(ctx)
            ctx.log(f"  M2 block {b + 1}/{q['blocks']} arm {arm}")
            r, summ, run_dir = vi_tune_run(ctx, rec, f"b{b}_{arm}", frames=q["frames"], warmup=q["warmup"],
                                           capture="inproc" if arm == "A" else "etw")
            m = strip_private(inproc_metrics(run_dir, qpf_of(ctx)))
            ok = r.exit_code in VI_TUNE_RUN_OK and summ is not None and m.get("frames", 0) > 1
            fails = gate_failures(summ)
            gates.update(f"{arm}:{g}" for g in fails)
            entry[arm] = {"ok": ok, "exit_code": r.exit_code, "app_low_1pct_fps": m.get("app_low_1pct_fps") if ok else None,
                          "app_low_1pct_sufficient": m.get("app_low_1pct_sufficient"),
                          "pkg_w": num(dig(summ, "telemetry", "power", "pkg", "avg_w")) if ok else None,
                          "telemetry_valid": dig(summ, "telemetry", "valid"), "vi_tune_cpu_s": r.cpu_s if ok else None,
                          "capture_source": dig(summ, "capture_source"), "gate_failures": fails,
                          "summary": rec.raw(run_dir / "summary.json") if summ else None}
            ctx.settle(q["settle_s"])
        blocks.append(entry)
    rec.results["blocks_file"] = rec.write_json("blocks.json", blocks)
    complete = [x for x in blocks if "A" in x and "B" in x]

    def series(arm: str, key: str) -> list:
        return [x[arm][key] for x in complete]

    def low_series(arm: str) -> list:
        # A 1 % low whose tail holds < 20 frames is undefined, as in vi_tune's smoothness objective
        # (src/tune/scoring.cpp objective_value, Smoothness: app.low_1pct.sufficient); blocks.json keeps the raw value.
        return [x[arm]["app_low_1pct_fps"] if x[arm].get("app_low_1pct_sufficient") else None for x in complete]

    rec.results["app_low_1pct_fps"] = stats.paired(low_series("A"), low_series("B"))
    rec.results["pkg_w"] = stats.paired(series("A", "pkg_w"), series("B", "pkg_w"))
    rec.results["vi_tune_cpu_s"] = stats.paired(series("A", "vi_tune_cpu_s"), series("B", "vi_tune_cpu_s"))
    rec.results["gate_failures_seen"] = dict(sorted(gates.items()))
    rec.notes.append("app-cadence 1 % low is computed from refrender's own frames_inproc.csv in both arms "
                     "(src/core/frame_stats.cpp definition), so both arms use the same clock and frames; a block whose "
                     "tail holds fewer than 20 frames has no defined 1 % low and leaves the comparison")
    rec.notes.append("CPU time is vi_tune.exe's total (user + kernel, all cores; GetProcessTimes on the campaign's own "
                     "child); the B - A shift estimates the ETW capture's CPU cost. Its LP-E share is not measurable "
                     "with the existing tools (no per-core-class CPU accounting; the capture threads are not pinned)")
    if any(g.endswith(":foreground") for g in gates):
        rec.notes.append("every vi_tune run fails the foreground gate by design (the renderer never takes the focus); "
                         "the numbers come from the run summaries regardless")
    if len(complete) < q["blocks"]:
        rec.notes.append(f"only {len(complete)} of {q['blocks']} blocks completed")
    usable = rec.results["app_low_1pct_fps"]["pairs"] or rec.results["pkg_w"]["pairs"]
    return "measured" if usable else "failed"


# ---- M3 ------------------------------------------------------------------------------------------------------------


def m3(ctx: Ctx, rec: Record) -> str:
    q = ctx.p["M3"]
    rec.results["design"] = (f"{q['blocks']} blocks, arm order alternating; A = vi_telemetry_probe --seconds "
                             f"{q['seconds']} --no-igcl --no-pdh --no-battery (EMI only), B = the full sampler "
                             "(EMI + IGCL + PDH + battery); no workload (idle desktop), so the sampler's own cost is not "
                             "masked by a renderer; B - A reported")
    blocks: list[dict] = []
    for b in range(q["blocks"]):
        entry: dict[str, Any] = {"block": b, "order": block_order(b)}
        for arm in block_order(b):
            check(ctx)
            ctx.log(f"  M3 block {b + 1}/{q['blocks']} arm {arm}")
            sp = rec.dir / f"b{b}_{arm}_summary.json"
            argv = [ctx.exe("vi_telemetry_probe.exe"), "--seconds", str(q["seconds"]), "--summary", str(sp)]
            if arm == "A":
                argv += ["--no-igcl", "--no-pdh", "--no-battery"]
            r = ctx.runner.run(argv, log_dir=rec.dir / "logs", name=f"b{b}_{arm}", timeout_s=q["seconds"] + 120,
                               env=ctx.child_env)
            rec.add_command(r)
            summ = read_json(sp)
            ok = r.exit_code == 0 and summ is not None
            entry[arm] = {"ok": ok, "exit_code": r.exit_code,
                          "pkg_w": num(dig(summ, "power", "pkg", "avg_w")) if ok else None,
                          "window_s": num(dig(summ, "seconds")), "valid": dig(summ, "valid"),
                          "probe_cpu_s": r.cpu_s if ok else None, "summary": rec.raw(sp) if summ else None}
            ctx.settle(q["settle_s"])
        blocks.append(entry)
    rec.results["blocks_file"] = rec.write_json("blocks.json", blocks)
    complete = [x for x in blocks if "A" in x and "B" in x]
    rec.results["pkg_w"] = stats.paired([x["A"]["pkg_w"] for x in complete], [x["B"]["pkg_w"] for x in complete])
    rec.results["probe_cpu_s"] = stats.paired([x["A"]["probe_cpu_s"] for x in complete],
                                              [x["B"]["probe_cpu_s"] for x in complete])
    rec.notes.append("PKG W is the EMI RAPL package channel averaged over each probe's own window (power.pkg.avg_w); "
                     "probe CPU time is the probe process's total (GetProcessTimes on the campaign's own child)")
    return "measured" if rec.results["pkg_w"]["pairs"] else "failed"


# ---- M4 ------------------------------------------------------------------------------------------------------------


def m4(ctx: Ctx, rec: Record) -> str:
    q = ctx.p["M4"]
    rec.results["design"] = (f"{q['runs']} refrender runs of {q['frames']} measured frames (after {q['warmup']} warm-up) "
                             "with the null scene (object_count 1, shading 0, no particles, no CPU jobs) at vsync 1, "
                             "windowed, --no-activate; in-process DXGI frame statistics")
    runs: list[dict] = []
    pooled_app: list[float] = []
    pooled_disp: list[float] = []
    hitches = intervals = gaps = samples = 0
    for i in range(q["runs"]):
        check(ctx)
        ctx.log(f"  M4 run {i + 1}/{q['runs']}")
        res = refrender_direct(ctx, rec, f"run{i}", null_scene(ctx), frames=q["frames"], warmup=q["warmup"])
        summ = res["summary"]
        m = inproc_metrics(res["dir"], qpf_of(ctx, summ))
        ok = res["result"].exit_code == 0 and bool(m.get("_app_ms"))
        h = stats.hitch_rate(m.get("_display_ms", []))
        entry = {"run": i, "ok": ok, "exit_code": res["result"].exit_code, **strip_private(m),
                 "display_hitches": h["hitches"], "display_intervals": h["intervals"],
                 "display_hitch_rate": h["rate"], "display_median_ms": h["median_ms"],
                 "refrender_gaps_with_repeated_vblank": dig(summ, "display_interval", "gaps_with_repeated_vblank"),
                 "refrender_app_low_1pct_fps": dig(summ, "app_cadence_ms", "low_1pct_fps"),
                 "summary": rec.raw(res["dir"] / "summary.json") if summ else None}
        runs.append(entry)
        if ok:
            pooled_app += m["_app_ms"]
            pooled_disp += m["_display_ms"]
            hitches += h["hitches"]
            intervals += h["intervals"]
            gaps += m["display_repeated_vblank_gaps"]
            samples += m["display_samples"]
    rec.results["runs_file"] = rec.write_json("runs.json", runs)
    rec.results["runs_ok"] = sum(1 for r in runs if r["ok"])
    rec.results["runs_total"] = len(runs)
    if not pooled_app:
        return "failed"
    a = stats.frame_time_stats(pooled_app)
    d = stats.frame_time_stats(pooled_disp)
    rec.results["pooled"] = {"app_intervals": a["count"], "app_low_1pct_fps": a["low_1pct_fps"],
                             "app_low_1pct_sufficient": a["low_1pct_sufficient"], "app_p99_ms": a["p99_ms"],
                             "display_intervals": d["count"], "display_low_1pct_fps": d["low_1pct_fps"],
                             "display_hitches": hitches, "display_hitch_rate": hitches / intervals if intervals else None,
                             "repeated_vblank_gaps": gaps, "display_samples": samples}
    rec.notes.append("hitch = a display interval longer than 1.5 x its run's median (vi_tune's rule, "
                     "src/tune/scoring.cpp score_run), applied to refrender's in-process DXGI display intervals "
                     "(renderer.cpp:1342-1367), not to ETW display cadence")
    mismatch = [r["run"] for r in runs if r["ok"] and r["refrender_gaps_with_repeated_vblank"] is not None
                and r["refrender_gaps_with_repeated_vblank"] != r.get("display_repeated_vblank_gaps")]
    if mismatch:
        rec.notes.append(f"recomputed repeated-vblank gaps differ from refrender's summary in runs {mismatch}")
    return "measured"


# ---- M5 ------------------------------------------------------------------------------------------------------------


def m5(ctx: Ctx, rec: Record) -> str:
    if not ctx.etw_ready:
        rec.notes.append("live ETW capture is not ready (vi_tune doctor: OA-4): nothing can observe the frame types")
        return "skipped"
    q = ctx.p["M5"]
    write_settings(ctx.data_dir / "refrender" / "settings.json", scene(ctx))
    rec.results["design"] = (f"vi_tune run refrender --set frame_gen=on --set xell=on --capture etw, {q['frames']} "
                             f"frames after {q['warmup']}: vi_tune's ETW session starts after the launch and is drained "
                             "when the renderer exits; FrameType counted in its frames.csv")
    r, summ, run_dir = vi_tune_run(ctx, rec, "fg_on", frames=q["frames"], warmup=q["warmup"], capture="etw",
                                   sets=["frame_gen=on", "xell=on"])
    if summ is not None and summ.get("exit_code") == 5:
        rec.notes.append("refrender exit 5: XeSS-FG unavailable on this machine (feature registry)")
        return "not_measurable"
    rows = read_csv(run_dir / "frames.csv")
    inproc = read_csv(run_dir / "frames_inproc.csv")
    if r.exit_code not in VI_TUNE_RUN_OK or summ is None or not inproc:
        rec.notes.append(f"the FG run failed (vi_tune exit {r.exit_code}; see the logs)")
        return "failed"
    in_ids = etw_rows_in_ids(rows, q["warmup"], q["frames"])
    fg_sum = sum(int(v) for v in (x.get("fg_frames_presented", "") for x in inproc) if v.isdigit())
    types_all = dict(Counter(x.get("FrameType", "") for x in rows))
    env = read_json(run_dir / "env.json")
    rec.results.update({
        "driver": dig(env, "umd_version"), "capture_source": summ.get("capture_source"),
        "etw_rows": len(rows), "etw_frame_types": types_all,
        "etw_rows_in_measured_ids": len(in_ids),
        "etw_frame_types_in_measured_ids": dict(Counter(x.get("FrameType", "") for x in in_ids)),
        "intel_xefg_seen": types_all.get("Intel XeSS-FG", 0) > 0,
        "vi_tune_window_frame_types": dig(summ, "score", "frame_types"),
        "vi_tune_fg_frames": dig(summ, "score", "fg_frames"),
        "vi_tune_tags": dig(summ, "gates", "tags"),
        "inproc_measured_frames": len(inproc), "inproc_fg_frames_presented_sum": fg_sum,
        "inproc_fg_frames_presented_values": dict(Counter(x.get("fg_frames_presented", "") for x in inproc)),
        "etw_csv": rec.raw(run_dir / "frames.csv") if (run_dir / "frames.csv").exists() else None,
        "summary": rec.raw(run_dir / "summary.json")})
    if (run_dir / "env.json").exists():
        rec.raw(run_dir / "env.json")
    rec.notes.append("the capture CSV's FrameType merges PresentFrameType and FlipFrameType (PresentMon metrics): which of "
                     "the two events carried Intel_XEFG is not measurable from the CSV")
    rec.notes.append("measured ids = AppFrameId in [warm-up, warm-up + frames), the frames refrender recorded")
    if not rows:
        rec.notes.append("the capture holds no row of the renderer: nothing can be concluded about the frame types")
        return "failed"
    return "measured"


# ---- M6 ------------------------------------------------------------------------------------------------------------


def m6(ctx: Ctx, rec: Record) -> str:
    q = ctx.p["M6"]
    write_settings(ctx.data_dir / "refrender" / "settings.json", scene(ctx))
    rec.results["design"] = (f"shading_iterations levels {q['levels']} x {q['reps']} rep(s) (order reversed every other "
                             f"rep), vi_tune run --capture inproc, {q['frames']} frames after {q['warmup']}; power over "
                             "vi_tune's measurement window from its telemetry summary")
    runs: list[dict] = []
    for rep in range(q["reps"]):
        levels = q["levels"] if rep % 2 == 0 else list(reversed(q["levels"]))
        for lv in levels:
            check(ctx)
            ctx.log(f"  M6 rep {rep + 1}/{q['reps']} shading_iterations={lv}")
            r, summ, run_dir = vi_tune_run(ctx, rec, f"r{rep}_s{lv}", frames=q["frames"], warmup=q["warmup"],
                                           capture="inproc", sets=[f"shading_iterations={lv}"])
            ok = r.exit_code in VI_TUNE_RUN_OK and summ is not None
            runs.append({"rep": rep, "level": lv, "ok": ok, "exit_code": r.exit_code,
                         "pkg_w": num(dig(summ, "telemetry", "power", "pkg", "avg_w")),
                         "pp1_w": num(dig(summ, "telemetry", "power", "pp1", "avg_w")),
                         "igcl_gpu_w": num(dig(summ, "telemetry", "power", "igcl_gpu", "avg_w")),
                         "gpu_busy_pct": num(dig(summ, "telemetry", "gpu", "busy_pct")),
                         "telemetry_valid": dig(summ, "telemetry", "valid"),
                         "app_avg_fps": num(dig(summ, "score", "app", "avg_fps")),
                         "summary": rec.raw(run_dir / "summary.json") if summ else None})
            ctx.settle(q["settle_s"])
    rec.results["runs_file"] = rec.write_json("runs.json", runs)
    ok_runs = [r for r in runs if r["ok"]]
    if not ok_runs:
        return "failed"
    per_level = {}
    for lv in q["levels"]:
        rs = [r for r in ok_runs if r["level"] == lv]
        med = {k: stats.median([r[k] for r in rs if r[k] is not None]) for k in ("pkg_w", "pp1_w", "igcl_gpu_w",
                                                                                   "gpu_busy_pct")}
        med = {k: (v if math.isfinite(v) else None) for k, v in med.items()}
        med["igcl_over_pp1"] = (med["igcl_gpu_w"] / med["pp1_w"]) if med["igcl_gpu_w"] and med["pp1_w"] else None
        per_level[str(lv)] = med
    rec.results["per_level_median"] = per_level
    for src in ("pp1_w", "igcl_gpu_w"):
        pts = [(r["level"], r[src]) for r in ok_runs if r[src] is not None]
        rec.results[f"spearman_level_vs_{src}"] = stats.spearman_rho([p[0] for p in pts], [p[1] for p in pts])
    rec.results["sources_tracking_load"] = tracking_sources(per_level, q["levels"])
    rec.notes.append("criterion (campaign's own, stated before the data): a source qualifies as 'GPU W' when its "
                     "median power per level rises strictly with the controlled shading level, every level measured "
                     "(Spearman rho of level vs per-level median = 1); rho over all runs is reported too, but with "
                     "replicated levels its maximum is below 1 (0.956 for 3 levels x 2 reps); the label is decided by "
                     "the integration step from these numbers")
    return "measured"


def tracking_sources(per_level: dict[str, dict], levels: list[int]) -> list[str]:
    """Sources whose per-level median power rises strictly with the shading level (every level needs a value).
    Spearman rho over all runs cannot be the test: tied levels cap it below 1 even for a perfectly monotonic source."""
    out = []
    for src in ("pp1_w", "igcl_gpu_w"):
        meds = [(per_level.get(str(lv)) or {}).get(src) for lv in sorted(levels)]
        if len(meds) >= 2 and all(m is not None for m in meds) and all(b > a for a, b in zip(meds, meds[1:])):
            out.append(src)
    return out


# ---- M7 ------------------------------------------------------------------------------------------------------------

_POWER_LINE = re.compile(r"power mode \((AC|DC)\):\s*([a-z_]+)")


def m7(ctx: Ctx, rec: Record) -> str:
    sub: dict[str, Any] = {}
    # (a) process-default CPU sets: inheritance and retargeting (helper child: tools/campaign/cpuset_probe.py)
    check(ctx)
    out = rec.dir / "cpuset_probe.json"
    rec.dir.mkdir(parents=True, exist_ok=True)
    r = ctx.runner.run([ctx.python, "-I", str(ctx.repo / "tools" / "campaign" / "cpuset_probe.py"), "--out", str(out)],
                       log_dir=rec.dir / "logs", name="cpuset_probe", timeout_s=120, env=ctx.child_env)
    rec.add_command(r)
    data = read_json(out)
    if r.exit_code == 0 and data:
        sub["cpu_sets"] = {"status": "measured", "source": rec.raw(out), "verdicts": data.get("verdicts"),
                           "method": data.get("method")}
    else:
        sub["cpu_sets"] = {"status": "failed", "reason": f"cpuset_probe exit {r.exit_code}"}
    # (b) Game Mode allocation flags for a FOREGROUND D3D12 app
    sub["game_mode_flags"] = {
        "status": "not_measurable",
        "reason": "needs the D3D12 app in the foreground, and the campaign never takes the focus (owner rule); no "
                  "existing tool reports Game Mode's per-process allocation. wave-1 noted Game Mode allocated no CPU "
                  "sets (docs/PHASE1_DESIGN.md wave-1 notes); re-check by hand with refrender in the foreground"}
    # (c) does PowerSetUserConfigured*PowerMode need elevation on this build? (OA-11 opt-in only)
    if not ctx.allow_power_mode:
        sub["power_mode_elevation"] = {"status": "skipped", "reason": "OA-11: run with --allow-power-mode to test it "
                                                                      "(sets the CURRENT mode again: no change)"}
    else:
        sub["power_mode_elevation"] = _m7_power(ctx, rec)
    rec.results.update(sub)
    statuses = [v["status"] for v in sub.values()]
    if "failed" in statuses:  # a failed sub-question must reach the record status (and so the --publish gate)
        rec.notes.append("failed sub-question(s): " + ", ".join(k for k, v in sub.items() if v["status"] == "failed"))
        return "failed"
    return "measured" if "measured" in statuses else "not_measurable"


def _m7_power(ctx: Ctx, rec: Record) -> dict:
    check(ctx)
    write_settings(ctx.data_dir / "refrender" / "settings.json", null_scene(ctx))
    plan = ctx.runner.run([ctx.exe("vi_tune.exe"), "--games-dir", str(ctx.games_dir), "plan", "refrender",
                           "--power-mode", "balanced", "--json"], log_dir=rec.dir / "logs", name="power_plan",
                          timeout_s=120, env=ctx.child_env)
    rec.add_command(plan)
    try:
        doc = json.loads(plan.stdout())
    except ValueError:
        return {"status": "failed", "reason": f"vi_tune plan exit {plan.exit_code}: no JSON"}
    text = doc.get("power_mode") if isinstance(doc.get("power_mode"), str) else ""
    cur = dict(_POWER_LINE.findall(text))
    ac, dc = cur.get("AC"), cur.get("DC")
    if not ac or ac != dc or ac not in ("best_efficiency", "balanced", "best_performance"):
        return {"status": "skipped", "current": cur,
                "reason": "the current AC and DC user power modes differ or are not one of the three documented "
                          "modes: setting one value for both would change a setting, so nothing was set"}
    q = ctx.p["M7"]
    r, summ, _ = vi_tune_run(ctx, rec, "power_same_mode", frames=q["power_frames"], warmup=30, capture="inproc",
                             extra=["--power-mode", ac])
    err = r.stderr()
    failed = "power mode change failed" in err
    if r.exit_code in VI_TUNE_RUN_OK and summ is not None and not failed:
        return {"status": "measured", "current": cur, "set_mode": ac, "elevated": False,
                "answer": "PowerSetUserConfiguredACPowerMode/DCPowerMode succeeded from an unelevated token "
                          "(vi_tune journaled, set the current mode again and restored it)"}
    if failed:
        line = next((x for x in err.splitlines() if "power mode change failed" in x), "")
        return {"status": "measured", "current": cur, "set_mode": ac, "elevated": False,
                "answer": "the set call failed unelevated: " + line.strip()}
    return {"status": "failed", "reason": f"vi_tune run exit {r.exit_code}"}


# ---- M8 ------------------------------------------------------------------------------------------------------------


def m8(ctx: Ctx, rec: Record) -> str:
    hags = (ctx.doctor or {}).get("hags") or {}
    rec.results["hags"] = {"supported": hags.get("supported"), "enabled": hags.get("enabled"),
                           "source": "preflight/doctor.json"}
    if not ctx.etw_ready:
        rec.results["present_modes"] = {"status": "skipped", "reason": "live ETW capture not ready (OA-4)"}
        return "measured" if hags else "failed"
    q = ctx.p["M8"]
    write_settings(ctx.data_dir / "refrender" / "settings.json", scene(ctx))
    modes: dict[str, Any] = {}
    for name, sets in (("windowed", []), ("borderless", ["output_mode=borderless", "width=0", "height=0"])):
        check(ctx)
        ctx.log(f"  M8 {name}")
        r, summ, run_dir = vi_tune_run(ctx, rec, name, frames=q["frames"], warmup=q["warmup"], capture="etw",
                                       sets=sets)
        rows = read_csv(run_dir / "frames.csv")
        ok = r.exit_code in VI_TUNE_RUN_OK and summ is not None and bool(rows)
        dist = dict(Counter(x.get("PresentMode", "") for x in rows))
        win_dist = dict(Counter(x.get("PresentMode", "") for x in etw_rows_in_ids(rows, q["warmup"], q["frames"])))
        modes[name] = {"ok": ok, "rows": len(rows), "present_modes": dist, "present_modes_in_measured_ids": win_dist,
                       "independent_flip_seen": any("Independent Flip" in k for k in dist),
                       "etw_csv": rec.raw(run_dir / "frames.csv") if rows else None}
    rec.results["present_modes"] = modes
    rec.results["design"] = (f"vi_tune run refrender --capture etw, {q['frames']} frames after {q['warmup']}, windowed "
                             f"{ctx.p['window'][0]}x{ctx.p['window'][1]} and borderless monitor-sized; PresentMode "
                             "counted in vi_tune's frames.csv")
    rec.notes.append("both windows are non-activated (never foreground); a borderless window that does not own the "
                     "focus may not get the same present mode as a focused one, so these counts describe "
                     "non-foreground windows only")
    failed = [n for n, v in modes.items() if not v["ok"]]
    if failed:  # each window mode is its own question: one failed run makes the record failed
        rec.notes.append("present-mode run(s) failed: " + ", ".join(failed))
        return "failed"
    return "measured"


# ---- M9 ------------------------------------------------------------------------------------------------------------

M9_STEPS = [
    "Install GTA V Enhanced through its official store and launch it once through the platform launcher.",
    "Story Mode only (never GTA Online); optionally set -nobattleye in the launcher for Story Mode (OA-7).",
    "Run `vi_tune learn gtav_enhanced` while you start the game yourself; review the proposed "
    "config/games/gtav_enhanced.local.json.",
    "Then `vi_tune plan gtav_enhanced --knob <observed knob>=a,b --plan ofat` and, after reading the dry run, a small "
    "`vi_tune sweep` (tier T2 at most, kernel anti-cheat policy). Stop at the first sign of a kick.",
]


def m9(ctx: Ctx, rec: Record) -> str:
    rec.results["manual_steps"] = M9_STEPS
    rec.notes.append("OA-7: GTA V Enhanced is owned but not installed (STATE.md); the rehearsal is manual by design "
                     "and never automated by the campaign")
    return "skipped"


# ---- M10 -----------------------------------------------------------------------------------------------------------


def m10(ctx: Ctx, rec: Record) -> str:
    q = ctx.p["M10"]
    write_settings(ctx.data_dir / "refrender" / "settings.json", scene(ctx))
    capture = "etw" if ctx.etw_ready else "inproc"
    out = rec.dir / "sweep"
    argv = [ctx.exe("vi_tune.exe"), "--games-dir", str(ctx.games_dir), "sweep", "refrender", "--plan", "ofat",
            "--knob", q["knob"], "--objective", "smoothness", "--capture", capture, "--reps", str(q["reps"]),
            "--frames", str(q["frames"]), "--warmup", str(q["warmup"]), "--cooldown", str(q["cooldown"]),
            "--seed", "20261211", "--out", str(out), "--json"]
    rec.results["design"] = (f"vi_tune sweep refrender --plan ofat --knob {q['knob']} --objective smoothness, "
                             f"{q['reps']} paired blocks, {q['frames']} frames after {q['warmup']}, capture {capture}, "
                             f"cooldown {q['cooldown']} s")
    r = ctx.runner.run(argv, log_dir=rec.dir / "logs", name="sweep", timeout_s=3 * 3600, env=ctx.child_env,
                       stop_requested=ctx.stop, forward_stop=True)
    rec.add_command(r)
    report = read_json(out / "report.json")
    rec.results["vi_tune_exit_code"] = r.exit_code
    if r.stop_forwarded:
        rec.notes.append("Ctrl+C was forwarded to vi_tune as Ctrl+Break: vi_tune stops after the current run, restores "
                         "every change and leaves the sweep resumable (`vi_tune sweep refrender --resume <dir>` with "
                         "VI_DATA_DIR=<run>/data); Ctrl+Break also reaches that run's renderer (only Ctrl+C is "
                         "shielded, tools/vi_tune/main.cpp), so the run in progress is recorded invalid")
    if report is None:
        rec.notes.append("no report.json was written")
        return "failed"
    for f in ("report.json", "report.md", "results.csv"):
        if (out / f).exists():
            rec.results[f.replace(".", "_")] = rec.raw(out / f)
    runs = report.get("runs") or []
    fails: Counter = Counter()
    for x in runs:
        for g in dig(x, "gates", "failures") or []:
            fails[str(g.get("gate"))] += 1
    rec.results["runs"] = len(runs)
    rec.results["valid_runs"] = sum(1 for x in runs if x.get("valid"))
    rec.results["gate_failures"] = dict(sorted(fails.items()))
    rec.results["power"] = report.get("power")
    rec.results["vi_tune_comparisons"] = report.get("comparisons")
    rec.results["reanalysis"] = reanalyse_waiving_foreground(report)
    rec.notes.append("the campaign re-analysis keeps only runs whose ONLY gate failure is 'foreground' (the renderer "
                     "never takes the focus by owner rule) and applies vi_tune's paired statistics to their objective "
                     "values; it does not evaluate the DisplayLatency limit - see the latency column of report.md")
    return "measured"


def reanalyse_waiving_foreground(report: dict) -> dict:
    """Paired HL shift (candidate - baseline) of the objective per block, over 'paired' runs (as vi_tune's own
    comparisons, src/tune/report.cpp build_report) whose only gate failure is 'foreground' (or none) and whose
    objective is defined."""
    configs = report.get("configs") or []
    base = next((c.get("id") for c in configs if c.get("baseline")), None)
    cands = [c.get("id") for c in configs if not c.get("baseline")]
    by: dict[tuple, float] = {}
    excluded = 0
    for x in report.get("runs") or []:
        if x.get("phase") != "paired":
            continue
        fails = {str(g.get("gate")) for g in dig(x, "gates", "failures") or []}
        obj = num(x.get("objective"))
        if fails - {"foreground"} or not x.get("objective_defined") or obj is None:
            excluded += 1
            continue
        by[(x.get("block"), x.get("config_id"))] = obj
    out: dict[str, Any] = {"baseline": base, "objective": report.get("objective"), "excluded_runs": excluded,
                           "comparisons": {}}
    blocks = sorted({b for b, _ in by})
    for c in cands:
        a = [by.get((b, base)) for b in blocks]
        bb = [by.get((b, c)) for b in blocks]
        out["comparisons"][str(c)] = stats.paired(a, bb)
    return out


# ---- markdown sections (summary.md) --------------------------------------------------------------------------------


def section_lines(m: dict) -> list[str]:
    """Human-readable lines for one record; every number names its raw file."""
    r = m.get("results") or {}
    mid = m["id"]
    L: list[str] = []
    if r.get("design"):
        L.append(f"Design: {r['design']}.")
        L.append("")
    if mid == "M1" and r.get("fma_gflops"):
        L.append(f"- scope: {r.get('scope')}")
        for k, v in r["fma_gflops"].items():
            L.append(f"- single-thread AVX2 FMA, {k} core: {fmt(v, 1)} GFLOPS (source: `{r.get('profile')}`)")
        if r.get("fma_p_over_e") is not None:
            L.append(f"- P / LP-E ratio: {fmt(r['fma_p_over_e'], 2)}; inversion of the FMA anomaly in STATE.md "
                     f"reproduced: {fmt(r.get('fma_inversion_reproduced'))}")
        mem = r.get("memory_at_start") or {}
        if mem:
            L.append(f"- memory load at start: {mem.get('memory_load_pct')} % ({mem.get('available_mb')} MB "
                     f"available; GlobalMemoryStatusEx, recorded in this record)")
    elif mid in ("M2", "M3") and r.get("blocks_file"):
        src = f"(source: `{r['blocks_file']}`)"
        if mid == "M2":
            L.append(f"- app-cadence 1 % low, B - A: {fmt_hl(r.get('app_low_1pct_fps'), 'fps')} {src}")
            L.append(f"- package power, B - A: {fmt_hl(r.get('pkg_w'), 'W')} {src}")
            L.append(f"- vi_tune.exe CPU time, B - A: {fmt_hl(r.get('vi_tune_cpu_s'), 's')} {src}")
            if r.get("gate_failures_seen"):
                L.append(f"- gate failures seen (arm:gate x runs): {r['gate_failures_seen']}")
        else:
            L.append(f"- package power, B - A: {fmt_hl(r.get('pkg_w'), 'W')} {src}")
            L.append(f"- probe CPU time, B - A: {fmt_hl(r.get('probe_cpu_s'), 's')} {src}")
        for key in ("app_low_1pct_fps", "pkg_w", "probe_cpu_s"):
            p = r.get(key)
            if p and p.get("pairs"):
                L.append(f"- medians of {key}: A {fmt(p['median_a'])}, B {fmt(p['median_b'])} {src}")
    elif mid == "M4" and r.get("pooled"):
        p = r["pooled"]
        src = f"(source: `{r['runs_file']}`)"
        L.append(f"- runs completed: {r.get('runs_ok')} of {r.get('runs_total')} {src}")
        L.append(f"- pooled app-cadence 1 % low: {fmt(p['app_low_1pct_fps'], 2)} fps over {p['app_intervals']} "
                 f"intervals (tail sufficient: {fmt(p['app_low_1pct_sufficient'])}) {src}")
        L.append(f"- pooled display-interval 1 % low: {fmt(p['display_low_1pct_fps'], 2)} fps over "
                 f"{p['display_intervals']} intervals {src}")
        L.append(f"- display hitches: {p['display_hitches']} of {p['display_intervals']} "
                 f"(rate {fmt(p['display_hitch_rate'], 5)}) {src}")
        L.append(f"- repeated-vblank gaps: {p['repeated_vblank_gaps']} in {p['display_samples']} DXGI samples {src}")
    elif mid == "M5" and "etw_rows" in r:
        src = f"(source: `{r.get('etw_csv')}`)"
        L.append(f"- driver: {r.get('driver')} (source: `M5/fg_on/run_000/env.json`)")
        L.append(f"- Intel XeSS-FG frame type seen in ETW: {fmt(r.get('intel_xefg_seen'))} {src}")
        L.append(f"- ETW rows of the renderer: {r['etw_rows']}, by FrameType: {r.get('etw_frame_types')} {src}")
        L.append(f"- rows with a measured frame id: {r.get('etw_rows_in_measured_ids')}, by FrameType: "
                 f"{r.get('etw_frame_types_in_measured_ids')} {src}")
        L.append(f"- vi_tune's window: frame types {r.get('vi_tune_window_frame_types')}, fg_frames "
                 f"{r.get('vi_tune_fg_frames')}, tags {r.get('vi_tune_tags')} (source: `{r.get('summary')}`)")
        L.append(f"- refrender measured frames: {r.get('inproc_measured_frames')}, sum of fg_frames_presented: "
                 f"{r.get('inproc_fg_frames_presented_sum')}, values {r.get('inproc_fg_frames_presented_values')} "
                 "(source: `M5/fg_on/run_000/frames_inproc.csv`)")
    elif mid == "M6" and r.get("per_level_median"):
        src = f"(source: `{r['runs_file']}`)"
        L.append("| shading_iterations | PKG W | RAPL PP1 W | IGCL GPU W | IGCL / PP1 | GPU busy % |")
        L.append("|---|---|---|---|---|---|")
        for lv, v in r["per_level_median"].items():
            L.append(f"| {lv} | {fmt(v['pkg_w'], 2)} | {fmt(v['pp1_w'], 2)} | {fmt(v['igcl_gpu_w'], 2)} | "
                     f"{fmt(v['igcl_over_pp1'], 2)} | {fmt(v['gpu_busy_pct'], 1)} |")
        L.append("")
        L.append(f"- medians per level {src}; Spearman rho level vs PP1: {fmt(r.get('spearman_level_vs_pp1_w'), 3)}, "
                 f"vs IGCL: {fmt(r.get('spearman_level_vs_igcl_gpu_w'), 3)}; sources tracking the load: "
                 f"{r.get('sources_tracking_load') or 'none'} (median per level rising strictly with the level)")
    elif mid == "M7":
        for key, label in (("cpu_sets", "process-default CPU sets"), ("game_mode_flags", "Game Mode flags"),
                           ("power_mode_elevation", "power-mode set without elevation")):
            v = r.get(key) or {}
            if not v:
                continue
            line = f"- {label}: {v.get('status')}"
            if v.get("verdicts"):
                line += f" - {v['verdicts']} (source: `{v.get('source')}`)"
            if v.get("answer"):
                line += f" - {v['answer']}"
            if v.get("reason"):
                line += f" - {v['reason']}"
            L.append(line)
    elif mid == "M8":
        h = r.get("hags") or {}
        L.append(f"- HAGS supported {fmt(h.get('supported'))}, enabled {fmt(h.get('enabled'))} (source: "
                 f"`{h.get('source')}`)")
        pm = r.get("present_modes") or {}
        for name in ("windowed", "borderless"):
            v = pm.get(name)
            if isinstance(v, dict):
                L.append(f"- {name}: run ok {fmt(v.get('ok'))}, {v.get('rows')} ETW rows, present modes "
                         f"{v.get('present_modes')} (measured ids: "
                         f"{v.get('present_modes_in_measured_ids')}), independent flip seen: "
                         f"{fmt(v.get('independent_flip_seen'))} (source: `{v.get('etw_csv')}`)")
        if pm.get("status") == "skipped":
            L.append(f"- present modes: skipped ({pm.get('reason')})")
    elif mid == "M9":
        L += [f"{i + 1}. {s}" for i, s in enumerate(r.get("manual_steps") or [])]
    elif mid == "M10" and "runs" in r:
        L.append(f"- vi_tune exit code {r.get('vi_tune_exit_code')}; runs {r['runs']}, valid {r.get('valid_runs')}; "
                 f"gate failures {r.get('gate_failures')} (source: `{r.get('report_json')}`)")
        pw = r.get("power") or {}
        if pw:
            L.append(f"- statistical power: {pw.get('status')} ({pw.get('blocks')} blocks, {pw.get('candidates')} "
                     f"candidate(s)) (source: `{r.get('report_json')}`)")
        re_ = r.get("reanalysis") or {}
        for cid, p in (re_.get("comparisons") or {}).items():
            L.append(f"- re-analysis (foreground gate waived), {cid} - {re_.get('baseline')}: "
                     f"{fmt_hl(p, 'fps')}; excluded runs {re_.get('excluded_runs')} (source: `{r.get('report_json')}`)")
        if r.get("report_md"):
            L.append(f"- archived report: `{r['report_md']}`")
    return L


RUNNERS = {"M1": m1, "M2": m2, "M3": m3, "M4": m4, "M5": m5, "M6": m6, "M7": m7, "M8": m8, "M9": m9, "M10": m10}
