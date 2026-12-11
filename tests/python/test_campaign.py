"""tools/campaign (wave 5): argument parsing, quiet classification, paired statistics on hand-computed values,
record/summary rendering, the --publish gate, and fake end-to-end runs (injected runner + Windows queries).
No GPU, no network, no real tool is started."""
from __future__ import annotations

import io
import json
import math
import os
import signal
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
CAMPAIGN = REPO / "tools" / "campaign"
if str(CAMPAIGN) not in sys.path:  # `python -I` puts no script directory on sys.path
    sys.path.insert(0, str(CAMPAIGN))

from campaign_lib import cli, measure, publish, quiet, records, stats  # noqa: E402
from campaign_lib.runner import CommandResult, Running  # noqa: E402

# ---- statistics (hand-computed) --------------------------------------------------------------------------------------


def test_walsh_and_hl_n6():
    d = [1, 2, 3, 4, 5, 6]
    w = stats.walsh_averages(d)
    assert w == [1, 1.5, 2, 2, 2.5, 2.5, 3, 3, 3, 3.5, 3.5, 3.5, 4, 4, 4, 4.5, 4.5, 5, 5, 5.5, 6]
    hl = stats.hodges_lehmann(d)
    # n = 6: [min, max] has 62/64 = 96.9 % > 95 %, so the policy takes t = 20: C = 2, [W(2), W(20)] at 60/64
    # (src/tune/include/vi/tune/stats.h:15-16).
    assert hl["shift"] == 3.5 and hl["c"] == 2 and hl["interval"]
    assert (hl["lo"], hl["hi"]) == (1.5, 5.5)
    assert hl["confidence"] == pytest.approx(60 / 64)


def test_hl_n7_interval_order_statistic():
    # n = 7, M = 28. P0(T+ >= 28) = 1/128, >= 27: 2/128, >= 26: 3/128, >= 25: 5/128 (complements summing to
    # 0, 1, 2, 3 = {}, {1}, {2}, {3}/{1,2}). Confidences 126/128, 124/128, 122/128 (95.3 %) exceed 95 %;
    # t = 25 gives 118/128 = 92.2 % -> C = 28 + 1 - 25 = 4.
    d = [-3, 1, 2, 4, 7, 8, 10]
    hl = stats.hodges_lehmann(d)
    w = stats.walsh_averages(d)
    assert hl["c"] == 4 and hl["confidence"] == pytest.approx(118 / 128)
    assert (hl["lo"], hl["hi"]) == (w[3], w[24])
    assert hl["shift"] == stats.median(w)


def test_hl_small_n():
    hl2 = stats.hodges_lehmann([-1, 3])  # Walsh -1, 1, 3; T+ uniform on {0..3}: [min, max] at 1 - 2/4 = 50 %
    assert (hl2["shift"], hl2["lo"], hl2["hi"], hl2["c"]) == (1, -1, 3, 1)
    assert hl2["interval"] and hl2["confidence"] == pytest.approx(0.5)
    hl1 = stats.hodges_lehmann([2.0])  # one pair: no interval with positive confidence
    assert hl1["shift"] == 2.0 and not hl1["interval"] and hl1["confidence"] == 0
    assert stats.hodges_lehmann([])["shift"] is None


def test_signed_rank_counts_and_sign_flip():
    assert stats.signed_rank_counts(3) == [1, 1, 1, 2, 1, 1, 1]
    assert sum(stats.signed_rank_counts(10)) == 2 ** 10
    assert stats.sign_flip_p([1, 2, 3, 4, 5, 6]) == pytest.approx(2 / 64)
    assert stats.sign_flip_p([-1, 3]) == 1.0
    # (2, 3, -1): |sum| 4; the 8 sign patterns give |sums| 4, 0, 2, 6, 6, 2, 0, 4 -> 4 of 8 are >= 4.
    assert stats.sign_flip_p([2, 3, -1]) == 0.5
    assert stats.sign_flip_p([]) == 1.0


def test_paired_drops_incomplete_blocks():
    p = stats.paired([10.0, None, 12.0, 11.0], [11.0, 9.0, math.nan, 12.5])
    assert p["diffs_b_minus_a"] == [1.0, 1.5] and p["pairs"] == 2
    assert p["min_attainable_p"] == 0.5 and p["sign_flip_p"] == 0.5
    assert p["median_a"] == 11.0  # finite A values 10, 12, 11


def test_frame_time_stats_low_definition():
    s = stats.frame_time_stats([10.0] * 99 + [50.0])  # ceil(1 % of 100) = 1 slowest frame: 50 ms -> 20 fps
    assert s["low_1pct_fps"] == pytest.approx(20.0) and s["p50_ms"] == 10.0 and not s["low_1pct_sufficient"]
    s2 = stats.frame_time_stats([10.0] * 148 + [40.0, 20.0])  # ceil(1.5) = 2 slowest: mean 30 ms
    assert s2["low_1pct_fps"] == pytest.approx(1000 / 30)
    # ceil(1 % of n) >= 20 holds from n = 1901 (ceil(19.01) = 20); n = 1900 gives exactly 19 tail frames.
    assert stats.tail_count(2000, 1.0) == 20 and stats.tail_sufficient(1901, 1.0)
    assert not stats.tail_sufficient(1900, 1.0)
    assert stats.percentile_sorted([1, 2, 3, 4], 50) == 2
    assert stats.frame_time_stats([math.nan, -1])["count"] == 0


def _row(pc, rc, sq):
    return {"dxgi_present_count": "" if pc is None else str(pc), "dxgi_present_refresh_count": "" if rc is None else str(rc),
            "dxgi_sync_qpc": "" if sq is None else str(sq)}


def test_display_intervals_follow_refrender_rule():
    rows = [_row(0, 10, 1000),     # present count 0 is a valid sample (std::optional::has_value)
            _row(1, 11, 2000),     # dp 1, dr 1 -> interval 1000 ticks = 10 ms at 100 kHz
            _row(1, 11, 2000),     # same present count: skipped, prev unchanged
            _row(None, 12, 3000),  # missing value: not a sample
            _row(3, 14, 4000),     # dp 2, dr 3 -> one repeated-vblank gap, no interval
            _row(4, 15, 5000)]     # dp 1 -> interval 10 ms
    d = stats.display_intervals(rows, 100_000)
    assert d["samples"] == 5 and d["gaps_with_repeated_vblank"] == 1
    assert d["intervals_ms"] == [10.0, 10.0]
    assert stats.app_cadence_ms([{"qpc_frame_start": "0"}, {"qpc_frame_start": "1666"}], 100_000) == [16.66]


def test_hitch_rate_and_spearman():
    h = stats.hitch_rate([16, 16, 16, 40, 16])  # median 16, 40 > 24 -> 1 of 5
    assert h["hitches"] == 1 and h["rate"] == pytest.approx(0.2)
    assert stats.spearman_rho([0, 64, 256], [3.0, 5.0, 9.0]) == pytest.approx(1.0)
    assert stats.spearman_rho([1, 2, 3], [5, 5, 5]) is None
    assert stats.ranks([3, 1, 3]) == [2.5, 1.0, 2.5]


def test_m6_criterion_survives_replicated_levels():
    # 3 levels x 2 reps, power strictly rising with the level: level ranks 1.5,1.5,3.5,3.5,5.5,5.5 vs power ranks 1..6
    # give rho = 16 / sqrt(16 * 17.5) = 0.956, so "rho over all runs = 1" can never hold with replicated levels.
    rho = stats.spearman_rho([0, 0, 64, 64, 256, 256], [1.0, 1.1, 2.0, 2.1, 3.0, 3.1])
    assert rho == pytest.approx(16 / math.sqrt(16 * 17.5))
    per_level = {"0": {"pp1_w": 1.05, "igcl_gpu_w": 1.2}, "64": {"pp1_w": 2.05, "igcl_gpu_w": 1.1},
                 "256": {"pp1_w": 3.05, "igcl_gpu_w": 4.0}}
    assert measure.tracking_sources(per_level, [0, 64, 256]) == ["pp1_w"]
    per_level["64"]["pp1_w"] = None  # a level without a value cannot show monotonicity
    assert measure.tracking_sources(per_level, [256, 0, 64]) == []


def test_reanalysis_waives_only_the_foreground_gate():
    fg = {"failures": [{"gate": "foreground", "reason": "x"}]}
    report = {"objective": "smoothness",
              "configs": [{"id": "c0", "baseline": True}, {"id": "c1", "baseline": False}],
              "runs": [{"phase": "null", "block": 0, "config_id": "c0", "gates": fg, "objective": 1.0, "objective_defined": True},
                       {"phase": "paired", "block": 0, "config_id": "c0", "gates": fg, "objective": 58.0, "objective_defined": True},
                       {"phase": "paired", "block": 0, "config_id": "c1", "gates": fg, "objective": 59.0, "objective_defined": True},
                       {"phase": "paired", "block": 1, "config_id": "c1", "gates": fg, "objective": 57.0, "objective_defined": True},
                       {"phase": "paired", "block": 1, "config_id": "c0", "objective": 55.0, "objective_defined": True,
                        "gates": {"failures": [{"gate": "foreground"}, {"gate": "tail_frames"}]}}]}
    r = measure.reanalyse_waiving_foreground(report)
    assert r["baseline"] == "c0" and r["excluded_runs"] == 1
    assert r["comparisons"]["c1"]["diffs_b_minus_a"] == [1.0]


# ---- arguments ---------------------------------------------------------------------------------------------------------


def test_parse_only_and_defaults():
    assert cli.parse_only(None) == measure.ALL_IDS
    assert cli.parse_only("m10, M2,M4") == ["M2", "M4", "M10"]
    for bad in ("", "M11", "M2,X"):
        with pytest.raises(ValueError):
            cli.parse_only(bad)
    a = cli.parse_args(["--quick", "--only", "M2,M4"], REPO)
    assert a.mode == "quick" and a.idle_minutes == 0 and a.ids == ["M2", "M4"] and not a.publish
    assert a.bin_dir == (REPO / "build" / "release" / "bin").resolve()
    b = cli.parse_args(["--publish", "--allow-power-mode"], REPO)
    assert b.mode == "full" and b.idle_minutes == 10 and b.publish and b.allow_power_mode
    with pytest.raises(SystemExit):
        cli.parse_args(["--idle-minutes", "-1"], REPO)
    with pytest.raises(SystemExit):
        cli.parse_args(["--only", "M0"], REPO)
    assert cli.run_id(datetime(2026, 12, 11, 3, 4, 5, tzinfo=timezone.utc)) == "campaign-20261211-030405Z"


def test_block_order_alternates():
    assert [measure.block_order(b) for b in range(4)] == [["A", "B"], ["B", "A"], ["A", "B"], ["B", "A"]]


# ---- quiet classification --------------------------------------------------------------------------------------------

CLEAN_DOCTOR = {"background": {"wsl_vm_running": False}, "power": {"effective_power_mode": "balanced"},
                "checks": [{"id": "defender", "status": "ok", "summary": "quiet"}], "ready": {"etw": True, "inproc": True},
                "hags": {"supported": True, "enabled": True}}
AC = {"ac_online": True, "battery_saver_on": False}


def test_quiet_when_nothing_found():
    v = quiet.classify(mode="full", processes=[{"name": "explorer.exe", "pid": 1}], power=AC, doctor=CLEAN_DOCTOR,
                       doctor_error=None, idle_minutes=10, idle_busy=0.02)
    assert v["quiet"] and v["reasons"] == []
    assert quiet.banner("full", True) == "QUIET" and quiet.banner("full", False) == "NOT QUIET"
    assert quiet.banner("quick", True) == "SMOKE"


def test_not_quiet_reasons():
    procs = [{"name": "Code.exe", "pid": 2}, {"name": "Code.exe", "pid": 3}, {"name": "msedge.exe", "pid": 4},
             {"name": "ms-teams.exe", "pid": 5}, {"name": "vmmemWSL", "pid": 6}, {"name": "OneDrive.exe", "pid": 7},
             {"name": "python.exe", "pid": 8}]
    doctor = json.loads(json.dumps(CLEAN_DOCTOR))
    doctor["background"]["wsl_vm_running"] = True
    doctor["checks"][0] = {"id": "defender", "status": "warn", "summary": "Defender used 1.2 CPU s"}
    v = quiet.classify(mode="full", processes=procs, power={"ac_online": False, "battery_saver_on": True},
                       doctor=doctor, doctor_error=None, idle_minutes=0, idle_busy=0.35, exclude_pids={8})
    text = " | ".join(v["reasons"])
    assert not v["quiet"]
    for needle in ("VS Code (Code.exe x2)", "Microsoft Edge", "Microsoft Teams", "WSL 2 VM", "not on AC power",
                   "battery saver", "wsl --shutdown", "Defender", "idle wait 0 min", "35.0 %"):
        assert needle in text, needle
    assert "OneDrive" not in text and any("OneDrive" in c for c in v["caveats"])
    assert v["noisy_processes"]["VS Code"] == {"Code.exe": 2}


def test_quiet_unknowns_are_reasons():
    v = quiet.classify(mode="full", processes=None, power=None, doctor=None, doctor_error="exit 1",
                       idle_minutes=10, idle_busy=None)
    assert not v["quiet"] and len(v["reasons"]) == 3
    # An empty snapshot and a doctor document without its Defender check are unknowns too, never "quiet".
    no_defender = {key: val for key, val in CLEAN_DOCTOR.items() if key != "checks"}
    v = quiet.classify(mode="full", processes=[], power=AC, doctor=no_defender, doctor_error=None,
                       idle_minutes=10, idle_busy=0.01)
    assert not v["quiet"] and len(v["reasons"]) == 2
    assert "process list" in v["reasons"][0] and "Defender state unknown" in v["reasons"][1]
    assert quiet.new_noise({"VS Code": {"Code.exe": 1}}, [{"name": "Code.exe", "pid": 1}, {"name": "zoom.exe", "pid": 2}]) == ["Zoom"]


# ---- records and rendering ---------------------------------------------------------------------------------------------


def test_redactor_and_record(tmp_path):
    run = tmp_path / "runs" / "campaign" / "c1"
    red = records.Redactor([(run, "<run>"), (tmp_path, "<repo>"), ("C:\\Users\\someone", "<home>")])
    rec = records.Record("M3", "t", run, False, red)
    rec.dir.mkdir(parents=True)
    out = rec.dir / "x.stdout.txt"
    out.write_text("hello", encoding="utf-8")
    rec.add_command(CommandResult([str(tmp_path / "bin" / "vi_tune.exe"), "--out", str(run / "M3" / "o"),
                                   "C:/users/SOMEONE/AppData/x"], 0, 1.23456, out, None))
    rec.results["v"] = math.nan
    rec.notes.append(f"see {run}\\M3")
    rec.finish("measured")
    j = rec.to_json()
    argv = [a.replace("\\", "/") for a in j["commands"][0]["argv"]]  # the token replaces the prefix only
    assert argv == ["<repo>/bin/vi_tune.exe", "--out", "<run>/M3/o", "<home>/AppData/x"]
    assert j["commands"][0]["seconds"] == 1.235 and j["raw_files"] == ["M3/x.stdout.txt"]
    assert j["results"]["v"] is None and j["notes"] == ["see <run>\\M3"]
    with pytest.raises(AssertionError):
        rec.finish("done")


def test_fmt_hl_and_markdown():
    p = stats.paired([1, 1, 1, 1, 1, 1], [2, 3, 4, 5, 6, 7])
    s = records.fmt_hl(p, "W")
    assert s.startswith("+3.500 W, [1.500, 5.500] (93.75 % exact), n = 6, sign-flip p = 0.0312")
    assert records.fmt_hl(stats.paired([], []), "W").startswith("n/a")
    summary = {"run_id": "campaign-x", "banner": "NOT QUIET", "mode": "full", "started_utc": "a", "ended_utc": "b",
               "quiet": {"reasons": ["apps running: VS Code"], "caveats": ["lid"]},
               "repo": {"git_commit": "abc", "dirty": True, "dirty_files": 2}, "binaries_note": "5 tools",
               "environment": {}, "stopped_by_owner": False,
               "measurements": [{"id": "M3", "title": "T", "status": "measured", "notes": ["n1"],
                                 "raw_files": ["M3/blocks.json"], "results": {"blocks_file": "M3/blocks.json", "pkg_w": p}}]}
    md = records.render_markdown(summary, {"M3": measure.section_lines(summary["measurements"][0])})
    assert "> **NOT QUIET**" in md and "> - apps running: VS Code" in md and "dirty working tree: 2" in md
    assert "package power, B - A: +3.500 W" in md and "(source: `M3/blocks.json`)" in md
    summary["banner"] = "SMOKE"
    assert "**SMOKE**" in records.render_markdown(summary, {})


# ---- publish gate ------------------------------------------------------------------------------------------------------


def _good_summary():
    return {"mode": "full", "quiet": {"quiet": True, "reasons": []}, "measurements": [{"id": "M1", "status": "measured"}],
            "stopped_by_owner": False, "repo": {"git_commit": "abc", "dirty": False}, "binaries_stale": False,
            "started_utc": "2026-12-11T03:00:00Z", "run_id": "campaign-20261211-030000Z"}


def test_publish_refusals():
    assert publish.refusal_reasons(_good_summary(), "clean text", "someone") == []
    assert publish.published_name(_good_summary()) == "2026-12-11_campaign-20261211-030000Z"
    cases = {
        "--quick": dict(mode="quick"),
        "NOT QUIET": dict(quiet={"quiet": False, "reasons": ["VS Code"]}),
        "failed measurement": dict(measurements=[{"id": "M2", "status": "failed"}]),
        "Ctrl+C": dict(stopped_by_owner=True),
        "dirty": dict(repo={"git_commit": "abc", "dirty": True}),
        "older than its sources": dict(binaries_stale=True),
    }
    for needle, patch in cases.items():
        s = _good_summary()
        s.update(patch)
        reasons = publish.refusal_reasons(s, "", "someone")
        assert len(reasons) == 1 and needle in reasons[0], (needle, reasons)
    assert any("user name" in r for r in publish.refusal_reasons(_good_summary(), "path of SomeOne", "someone"))
    assert any("absolute user path" in r for r in publish.refusal_reasons(_good_summary(), "C:\\Users\\x", "zz"))


# ---- fake end-to-end ---------------------------------------------------------------------------------------------------


class FakeWin:
    def __init__(self, processes=None):
        self.processes = processes if processes is not None else [{"name": "explorer.exe", "pid": 10, "ppid": 1}]

    def power_status(self):
        return {"ac_online": True, "battery_saver_on": False, "ac_line_status": 1, "battery_percent": 90}

    def process_list(self):
        return list(self.processes)

    def system_times(self):
        return (0, 0, 0)

    def busy_fraction(self, t0, t1):
        return 0.01

    def qpc_frequency(self):
        return 10_000_000

    def memory_status(self):
        return {"memory_load_pct": 40, "total_mb": 32000, "available_mb": 19000}


def _arg(argv, flag, default=None):
    return argv[argv.index(flag) + 1] if flag in argv else default


def _inproc_csv(path: Path, frames: int, fg: int = 0) -> None:
    lines = ["frame_id,qpc_frame_start,dxgi_present_count,dxgi_present_refresh_count,dxgi_sync_qpc,fg_frames_presented"]
    for i in range(frames):
        lines.append(f"{30 + i},{i * 166_667},{i + 1},{i + 11},{i * 166_667 + 5},{fg}")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


class FakeRunner:
    """Plays every tool the campaign starts by writing the outputs the real tool documents."""
    calls: list[list[str]] = []
    pid = 1000

    def __init__(self, env, cwd):
        self.env = env

    def start(self, argv, *, log_dir, name, env=None):
        log_dir.mkdir(parents=True, exist_ok=True)
        out_p, err_p = log_dir / f"{name}.stdout.txt", log_dir / f"{name}.stderr.txt"
        FakeRunner.pid += 1
        FakeRunner.calls.append([str(a) for a in argv])
        code, stdout, stderr = self.play([str(a) for a in argv], FakeRunner.pid)
        out_p.write_text(stdout, encoding="utf-8")
        err_p.write_text(stderr, encoding="utf-8")
        r = Running(argv, FakeRunner.pid, None, 0.0, out_p, err_p)
        r.result = CommandResult(list(argv), code, 0.5, out_p, err_p, cpu_s=0.25)
        return r

    def run(self, argv, *, log_dir, name, timeout_s=None, env=None, stop_requested=None, forward_stop=False):
        return self.start(argv, log_dir=log_dir, name=name, env=env).wait()

    def play(self, argv, pid):
        exe = Path(argv[2]).name if argv[1:2] == ["-I"] else Path(argv[0]).name  # python -I script.py ...
        if exe == "vi_tune.exe":
            cmd = next(a for a in argv[1:] if a in ("doctor", "run", "sweep", "plan"))
            if cmd == "doctor":
                return 0, json.dumps(CLEAN_DOCTOR), ""
            if cmd == "plan":
                return 0, json.dumps({"power_mode": "power mode (AC): balanced (x) -> balanced (x)\n"
                                                    "power mode (DC): balanced (x) -> balanced (x)"}), ""
            out = Path(_arg(argv, "--out"))
            if cmd == "run":
                rd = out / "run_000"
                fg_on = "frame_gen=on" in argv
                _inproc_csv(rd / "frames_inproc.csv", int(_arg(argv, "--frames")), fg=2 if fg_on else 0)
                etw = _arg(argv, "--capture") == "etw"
                if etw:  # vi_tune's own capture: frames.csv of the target (vi::capture::write_frames_csv columns)
                    rows = ["Application,ProcessID,PresentMode,FrameType,AppFrameId"]
                    rows += [f"refrender.exe,{pid + 1},Hardware Composed: Independent Flip,Application,{30 + i}"
                             for i in range(5)]
                    if fg_on:
                        rows += [f"refrender.exe,{pid + 1},Composed: Flip,Intel XeSS-FG,{30 + i}" for i in range(5)]
                    rd.mkdir(parents=True, exist_ok=True)
                    (rd / "frames.csv").write_text("\n".join(rows) + "\n", encoding="utf-8")
                    (rd / "env.json").write_text(json.dumps({"umd_version": "32.0.101.8860"}), encoding="utf-8")
                lv = next((int(s.split("=")[1]) for s in argv if s.startswith("shading_iterations=")), 16)
                summ = {"capture_source": _arg(argv, "--capture"), "gates": {"failures": [{"gate": "foreground"}]},
                        "telemetry": {"valid": True, "power": {"pkg": {"avg_w": 8.0 + (0.3 if etw else 0.0)},
                                                                "pp1": {"avg_w": 1.0 + lv / 100},
                                                                "igcl_gpu": {"avg_w": 1.5 + lv / 80}},
                                      "gpu": {"busy_pct": 20 + lv / 10}},
                        "score": {"app": {"avg_fps": 60.0}, "fg_frames": 5 if fg_on else 0,
                                  "frame_types": {"Application": 5, **({"Intel XeSS-FG": 5} if fg_on else {})}},
                        "exit_code": 0}
                rd.mkdir(parents=True, exist_ok=True)
                (rd / "summary.json").write_text(json.dumps(summ), encoding="utf-8")
                return 8, json.dumps(summ), ""
            out.mkdir(parents=True, exist_ok=True)  # sweep
            fg = {"failures": [{"gate": "foreground"}]}
            runs = [{"phase": "null", "block": 0, "config_id": "c0", "gates": fg, "objective": 60, "objective_defined": True}]
            for b in range(int(_arg(argv, "--reps"))):
                for cid, v in (("c0", 58.0 + b), ("c1", 59.0 + b)):
                    runs.append({"phase": "paired", "block": b, "config_id": cid, "gates": fg, "objective": v,
                                 "objective_defined": True, "valid": False})
            rep = {"objective": "smoothness", "configs": [{"id": "c0", "baseline": True}, {"id": "c1", "baseline": False}],
                   "runs": runs, "power": {"status": "insufficient power", "blocks": 2, "candidates": 1}, "comparisons": []}
            (out / "report.json").write_text(json.dumps(rep), encoding="utf-8")
            (out / "report.md").write_text("# report\n", encoding="utf-8")
            return 8, "{}", ""
        if exe == "vi_telemetry_probe.exe":
            if "--env" in argv:
                return 0, json.dumps({"environment": {"os": {"version": "10.0.26340.1"}, "umd_version": "32.0.101.8860",
                                                      "adapter_description": "Arc", "hags": {"enabled": True}}}), ""
            full = "--no-igcl" not in argv
            Path(_arg(argv, "--summary")).write_text(json.dumps(
                {"valid": True, "seconds": 5.0, "power": {"pkg": {"avg_w": 4.2 if full else 4.0}}}), encoding="utf-8")
            return 0, "", ""
        if exe == "hw_probe.exe":
            prof = {"schema": "studious-palm-tree/hardware_profile/1",
                    "cpu": {"bench": {"classes": [{"class": "performance", "fma_gflops": 120.0},
                                                  {"class": "efficiency", "fma_gflops": 80.0}]}}}
            if "--only" not in argv:
                prof.update(gpu={}, gpu_ext={}, phase1={})
            Path(_arg(argv, "--out")).write_text(json.dumps(prof), encoding="utf-8")
            return 0, "", ""
        if exe == "refrender.exe":
            out = Path(_arg(argv, "--out"))
            s = json.loads(Path(_arg(argv, "--settings")).read_text(encoding="utf-8"))
            _inproc_csv(out / "frames_inproc.csv", int(_arg(argv, "--bench-frames")),
                        fg=2 if s.get("frame_gen") == "on" else 0)
            (out / "summary.json").write_text(json.dumps(
                {"qpc_frequency": 10_000_000, "umd_version": "32.0.101.8860",
                 "display_interval": {"gaps_with_repeated_vblank": 0}, "app_cadence_ms": {"low_1pct_fps": 60.0}}),
                encoding="utf-8")
            assert "--no-activate" in argv
            return 0, "", ""
        if exe == "cpuset_probe.py":
            Path(_arg(argv, "--out")).write_text(json.dumps(
                {"method": "m", "verdicts": {"existing_threads_retargeted": "yes"}}), encoding="utf-8")
            return 0, "", ""
        if exe == "host_inventory.py":
            assert "--no-wsl" in argv  # the campaign never starts wsl.exe
            return 0, "", ""
        if exe == "render_profile.py":
            if "--out" in argv:
                Path(_arg(argv, "--out")).write_text("# profile\n", encoding="utf-8")
            return 0, "", ""
        raise AssertionError(f"unexpected command {argv}")


class FakeClock:
    def __init__(self):
        self.t = 0.0

    def monotonic(self):
        return self.t

    def sleep(self, s):
        self.t += max(s, 0.01)


def _fake_repo(tmp_path: Path) -> tuple[Path, Path]:
    repo = tmp_path / "repo"
    (repo / "config" / "games").mkdir(parents=True)
    (repo / "config" / "games" / "refrender.json").write_text(
        (REPO / "config" / "games" / "refrender.json").read_text(encoding="utf-8"), encoding="utf-8")
    bin_dir = repo / "build" / "release" / "bin"
    bin_dir.mkdir(parents=True)
    for b in measure.REQUIRED_BINARIES:
        (bin_dir / b).write_bytes(b"MZ fake")
    return repo, bin_dir


def _campaign(repo, argv, win=None, monkeypatch=None):
    args = cli.parse_args(argv + ["--bin-dir", str(repo / "build" / "release" / "bin")], repo)
    clock = FakeClock()
    out = io.StringIO()
    c = cli.Campaign(args, repo, runner_factory=FakeRunner, win=win or FakeWin(), sleep=clock.sleep,
                     clock=clock.monotonic, out=out, python="python.exe")
    return c, out


def test_fake_quick_run_end_to_end(tmp_path):
    repo, _ = _fake_repo(tmp_path)
    FakeRunner.calls = []
    c, out = _campaign(repo, ["--quick", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_OK, out.getvalue()
    run = tmp_path / "run"
    summary = json.loads((run / "summary.json").read_text(encoding="utf-8"))
    status = {m["id"]: m["status"] for m in summary["measurements"]}
    assert status == {"M1": "measured", "M2": "measured", "M3": "measured", "M4": "measured", "M5": "measured",
                      "M6": "measured", "M7": "measured", "M8": "measured", "M9": "skipped", "M10": "measured"}
    assert summary["banner"] == "SMOKE" and summary["mode"] == "quick"
    m = {x["id"]: x for x in summary["measurements"]}
    assert m["M2"]["results"]["pkg_w"]["diffs_b_minus_a"] == pytest.approx([0.3, 0.3])
    # 300 frames: a 1 % tail of 3 intervals is insufficient (< 20), so no block enters the 1 % low comparison.
    assert m["M2"]["results"]["app_low_1pct_fps"]["pairs"] == 0
    assert m["M3"]["results"]["pkg_w"]["hodges_lehmann"]["shift"] == pytest.approx(0.2)
    assert m["M5"]["results"]["intel_xefg_seen"] is True and m["M5"]["results"]["vi_tune_fg_frames"] == 5
    assert m["M5"]["results"]["inproc_fg_frames_presented_sum"] == 2 * 240
    assert m["M8"]["results"]["present_modes"]["borderless"]["independent_flip_seen"] is True
    assert not any(Path(a[0]).name == "vi_capture.exe" for a in FakeRunner.calls)
    assert m["M6"]["results"]["sources_tracking_load"] == ["pp1_w", "igcl_gpu_w"]
    assert m["M7"]["results"]["power_mode_elevation"]["status"] == "skipped"
    assert m["M7"]["results"]["game_mode_flags"]["status"] == "not_measurable"
    assert m["M10"]["results"]["reanalysis"]["comparisons"]["c1"]["diffs_b_minus_a"] == [1.0, 1.0]
    for x in summary["measurements"]:
        assert set(x) == {"id", "title", "status", "quiet", "started", "ended", "commands", "results", "raw_files",
                          "notes"}
        for f in x["raw_files"]:
            assert (run / f).exists(), f
    md = (run / "summary.md").read_text(encoding="utf-8")
    assert "**SMOKE**" in md and str(tmp_path) not in md and str(tmp_path) not in json.dumps(summary)
    # The campaign manifest keeps the renderer non-activating and vi_tune runs in the run's own data directory.
    manifest = json.loads((run / "games" / "refrender.json").read_text(encoding="utf-8"))
    assert manifest["launch_modes"]["bench"]["args"][-1] == "--no-activate"
    tune_calls = [a for a in FakeRunner.calls if a[0].endswith("vi_tune.exe") and "doctor" not in a]
    assert tune_calls and all("--games-dir" in a for a in tune_calls)
    assert (run / "preflight" / "doctor.json").exists() and (run / "preflight" / "quiet.json").exists()


def test_fake_quick_run_refuses_publish_and_only_subset(tmp_path):
    repo, _ = _fake_repo(tmp_path)
    c, out = _campaign(repo, ["--quick", "--only", "M3,M9", "--publish", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_PUBLISH_REFUSED
    assert "PUBLISH REFUSED" in out.getvalue() and "--quick" in out.getvalue()
    summary = json.loads((tmp_path / "run" / "summary.json").read_text(encoding="utf-8"))
    assert [m["id"] for m in summary["measurements"]] == ["M3", "M9"]
    assert not (repo / "docs" / "measurements").exists()


def test_not_quiet_full_run_refuses_publish(tmp_path):
    repo, _ = _fake_repo(tmp_path)
    win = FakeWin([{"name": "Code.exe", "pid": 5}, {"name": "msedge.exe", "pid": 6}])
    c, out = _campaign(repo, ["--only", "M3", "--publish", "--out", str(tmp_path / "run")], win=win)
    assert c.run() == cli.EXIT_PUBLISH_REFUSED
    summary = json.loads((tmp_path / "run" / "summary.json").read_text(encoding="utf-8"))
    assert summary["banner"] == "NOT QUIET" and not summary["quiet"]["quiet"]
    assert "NOT QUIET" in out.getvalue()
    assert "--publish will be refused at the end of this run" in out.getvalue()  # said before measuring


def test_quiet_full_run_publishes(tmp_path, monkeypatch):
    repo, _ = _fake_repo(tmp_path)
    monkeypatch.setattr(cli, "git_info", lambda r: {"git_commit": "abc123", "dirty": False, "dirty_files": 0})
    monkeypatch.setattr(cli.winapi, "username", lambda: "nobody-xyz")
    c, out = _campaign(repo, ["--only", "M1,M3", "--publish", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_OK, out.getvalue()
    pub = list((repo / "docs" / "measurements").glob("*_campaign-*.md"))
    assert len(pub) == 1 and pub[0].with_suffix(".json").exists()
    assert json.loads((repo / "config" / "hardware_profile.json").read_text(encoding="utf-8"))["phase1"] == {}
    assert "published: docs/measurements/" in out.getvalue()


def test_full_m1_passes_no_wsl_and_never_starts_wsl(tmp_path):
    repo, _ = _fake_repo(tmp_path)
    FakeRunner.calls = []
    c, out = _campaign(repo, ["--only", "M1", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_OK, out.getvalue()
    hi = [a for a in FakeRunner.calls if a[1:2] == ["-I"] and Path(a[2]).name == "host_inventory.py"]
    assert len(hi) == 1 and hi[0][3:5] == ["--no-wsl", "--profile"]
    assert not any(Path(a[0]).name.lower() in ("wsl", "wsl.exe") for a in FakeRunner.calls)
    # The FMA note names the STATE.md item, not a list number that changes when STATE.md is renumbered.
    summary = json.loads((tmp_path / "run" / "summary.json").read_text(encoding="utf-8"))
    m1 = next(m for m in summary["measurements"] if m["id"] == "M1")
    assert m1["status"] == "measured" and any("the FMA anomaly in STATE.md" in n for n in m1["notes"])
    assert "inversion of the FMA anomaly in STATE.md reproduced" in (tmp_path / "run" / "summary.md").read_text(
        encoding="utf-8")


def test_failed_measurement_blocks_publish_and_exit_code(tmp_path, monkeypatch):
    repo, _ = _fake_repo(tmp_path)
    monkeypatch.setattr(cli, "git_info", lambda r: {"git_commit": "abc123", "dirty": False, "dirty_files": 0})
    orig = FakeRunner.play

    def broken(self, argv, pid):
        if Path(argv[0]).name == "vi_telemetry_probe.exe" and "--seconds" in argv:
            return 1, "", "boom"
        return orig(self, argv, pid)

    monkeypatch.setattr(FakeRunner, "play", broken)
    c, out = _campaign(repo, ["--only", "M3", "--publish", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_PUBLISH_REFUSED
    assert "failed measurement(s): M3" in out.getvalue()


def test_missing_binaries_and_nonempty_out(tmp_path):
    repo, bin_dir = _fake_repo(tmp_path)
    (tmp_path / "run").mkdir()
    (tmp_path / "run" / "x").write_text("x", encoding="utf-8")
    c, out = _campaign(repo, ["--quick", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_USAGE and "not empty" in out.getvalue()
    (bin_dir / "hw_probe.exe").unlink()
    c, out = _campaign(repo, ["--quick", "--out", str(tmp_path / "run2")])
    assert c.run() == cli.EXIT_USAGE and "hw_probe.exe" in out.getvalue()
    assert not (tmp_path / "run2").exists()


def test_stop_request_skips_remaining_measurements(tmp_path):
    repo, _ = _fake_repo(tmp_path)
    c, out = _campaign(repo, ["--quick", "--only", "M3,M4,M9", "--out", str(tmp_path / "run")])
    orig = FakeRunner.play

    def stop_after_first_probe(self, argv, pid):
        r = orig(self, argv, pid)
        if Path(argv[0]).name == "vi_telemetry_probe.exe" and "--seconds" in argv:
            c.request_stop()
        return r

    FakeRunner.play = stop_after_first_probe
    try:
        assert c.run() == cli.EXIT_STOPPED
    finally:
        FakeRunner.play = orig
    summary = json.loads((tmp_path / "run" / "summary.json").read_text(encoding="utf-8"))
    st = {m["id"]: (m["status"], m["notes"]) for m in summary["measurements"]}
    assert st["M3"][0] == "skipped" and "stopped by the owner" in st["M3"][1][0]
    assert st["M4"][0] == "skipped" and st["M9"][0] == "skipped" and summary["stopped_by_owner"]


def test_power_mode_question_only_with_opt_in_and_current_mode(tmp_path):
    repo, _ = _fake_repo(tmp_path)
    FakeRunner.calls = []
    c, out = _campaign(repo, ["--quick", "--only", "M7", "--allow-power-mode", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_OK, out.getvalue()
    summary = json.loads((tmp_path / "run" / "summary.json").read_text(encoding="utf-8"))
    pm = summary["measurements"][0]["results"]["power_mode_elevation"]
    assert pm["status"] == "measured" and pm["set_mode"] == "balanced" and "succeeded" in pm["answer"]
    runs = [a for a in FakeRunner.calls if "run" in a and "--power-mode" in a]
    assert len(runs) == 1 and _arg(runs[0], "--power-mode") == "balanced"  # the current AC = DC mode, unchanged


def test_power_mode_refuses_when_ac_and_dc_differ(tmp_path, monkeypatch):
    repo, _ = _fake_repo(tmp_path)
    orig = FakeRunner.play

    def differing(self, argv, pid):
        if "plan" in argv:
            return 0, json.dumps({"power_mode": "power mode (AC): best_performance (a) -> balanced (b)\n"
                                                "power mode (DC): balanced (b) -> balanced (b)"}), ""
        return orig(self, argv, pid)

    monkeypatch.setattr(FakeRunner, "play", differing)
    FakeRunner.calls = []
    c, out = _campaign(repo, ["--quick", "--only", "M7", "--allow-power-mode", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_OK
    summary = json.loads((tmp_path / "run" / "summary.json").read_text(encoding="utf-8"))
    assert summary["measurements"][0]["results"]["power_mode_elevation"]["status"] == "skipped"
    assert not any("--power-mode" in a and "run" in a for a in FakeRunner.calls)


def test_m6_full_mode_replicated_levels_track_load(tmp_path, monkeypatch):
    # Full mode: 3 levels x 2 reps. Rep-to-rep variation makes the all-runs rho < 1 although both sources rise with
    # the level; the per-level medians still qualify both.
    repo, _ = _fake_repo(tmp_path)
    orig = FakeRunner.play
    n = {"i": 0}

    def varying(self, argv, pid):
        r = orig(self, argv, pid)
        if Path(argv[0]).name == "vi_tune.exe" and "run" in argv:
            n["i"] += 1
            sp = Path(_arg(argv, "--out")) / "run_000" / "summary.json"
            s = json.loads(sp.read_text(encoding="utf-8"))
            s["telemetry"]["power"]["pp1"]["avg_w"] += 0.001 * n["i"]
            s["telemetry"]["power"]["igcl_gpu"]["avg_w"] -= 0.001 * n["i"]
            sp.write_text(json.dumps(s), encoding="utf-8")
        return r

    monkeypatch.setattr(FakeRunner, "play", varying)
    c, out = _campaign(repo, ["--only", "M6", "--idle-minutes", "0", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_OK, out.getvalue()
    r = json.loads((tmp_path / "run" / "summary.json").read_text(encoding="utf-8"))["measurements"][0]["results"]
    assert n["i"] == 6 and r["spearman_level_vs_pp1_w"] < 0.999 and r["spearman_level_vs_igcl_gpu_w"] < 0.999
    assert r["sources_tracking_load"] == ["pp1_w", "igcl_gpu_w"]


def test_failed_sub_question_fails_the_record(tmp_path, monkeypatch):
    repo, _ = _fake_repo(tmp_path)
    orig = FakeRunner.play

    def broken(self, argv, pid):
        if argv[1:2] == ["-I"] and Path(argv[2]).name == "cpuset_probe.py":
            return 1, "", "boom"
        if Path(argv[0]).name == "vi_tune.exe" and "output_mode=borderless" in argv:
            return 1, "", "vi_tune: launch failed"
        return orig(self, argv, pid)

    monkeypatch.setattr(FakeRunner, "play", broken)
    c, out = _campaign(repo, ["--quick", "--only", "M7,M8", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_FAILED
    st = {m["id"]: m for m in json.loads((tmp_path / "run" / "summary.json").read_text(encoding="utf-8"))["measurements"]}
    assert st["M7"]["status"] == "failed" and st["M7"]["results"]["cpu_sets"]["status"] == "failed"
    assert st["M8"]["status"] == "failed" and st["M8"]["results"]["present_modes"]["windowed"]["ok"]
    assert any("borderless" in n for n in st["M8"]["notes"])


def test_stop_during_preflight_still_writes_the_summary(tmp_path, monkeypatch):
    repo, _ = _fake_repo(tmp_path)
    c, out = _campaign(repo, ["--quick", "--only", "M3,M4", "--out", str(tmp_path / "run")])
    orig = FakeRunner.play

    def stop_at_doctor(self, argv, pid):
        if "doctor" in argv:  # a real SIGINT: before the fix it raised KeyboardInterrupt here (no handler yet)
            signal.raise_signal(signal.SIGINT)
        return orig(self, argv, pid)

    monkeypatch.setattr(FakeRunner, "play", stop_at_doctor)
    assert c.run() == cli.EXIT_STOPPED
    summary = json.loads((tmp_path / "run" / "summary.json").read_text(encoding="utf-8"))
    assert summary["stopped_by_owner"] and [m["status"] for m in summary["measurements"]] == ["skipped", "skipped"]


def test_publish_scans_the_m1_profile(tmp_path, monkeypatch):
    repo, _ = _fake_repo(tmp_path)
    monkeypatch.setattr(cli, "git_info", lambda r: {"git_commit": "abc123", "dirty": False, "dirty_files": 0})
    monkeypatch.setattr(cli.winapi, "username", lambda: "nobody-xyz")
    orig = FakeRunner.play

    def leaky(self, argv, pid):
        r = orig(self, argv, pid)
        if Path(argv[0]).name == "hw_probe.exe":
            p = Path(_arg(argv, "--out"))
            prof = json.loads(p.read_text(encoding="utf-8"))
            prof["note"] = "C:/Users/someone/AppData/x"
            p.write_text(json.dumps(prof), encoding="utf-8")
        return r

    monkeypatch.setattr(FakeRunner, "play", leaky)
    c, out = _campaign(repo, ["--only", "M1", "--publish", "--out", str(tmp_path / "run")])
    assert c.run() == cli.EXIT_PUBLISH_REFUSED
    assert "absolute user path" in out.getvalue()
    assert not (repo / "docs" / "measurements").exists() and not (repo / "config" / "hardware_profile.json").exists()


def test_console_names_the_run_directory(tmp_path):
    # The default run directory lies inside the repo: the console shows it repo-relative (no personal data), so the
    # owner can find it; campaign.log holds the same line.
    repo, _ = _fake_repo(tmp_path)
    c, out = _campaign(repo, ["--quick", "--only", "M9"])
    assert c.run() == cli.EXIT_OK
    text = out.getvalue()
    assert f"-> runs/campaign/{c.run_id}" in text and f"summary: runs/campaign/{c.run_id}/summary.md" in text
    assert str(tmp_path) not in text
    assert f"summary: runs/campaign/{c.run_id}/summary.md" in (c.run_dir / "campaign.log").read_text(encoding="utf-8")


def test_staleness_compares_each_tool_with_its_own_sources(tmp_path):
    # An incremental build relinks only the dependents of an edit: an edit that none of the four tools is built from
    # (Track B, another executable's main) must not mark them stale, an edit in a tool's own sources must.
    repo, bin_dir = _fake_repo(tmp_path)
    now = time.time()
    for b in measure.REQUIRED_BINARIES:
        os.utime(bin_dir / b, (now, now))

    def src(rel: str, dt: float) -> None:
        p = repo / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("// x\n", encoding="utf-8")
        os.utime(p, (now + dt, now + dt))

    src("src/core/fs.cpp", -100)
    src("src/gpu_xlat/backend/hlsl_emitter.cpp", +300)  # newest file of the tree, built into none of the tools
    src("src/capture/tool/main.cpp", +200)               # vi_capture's own main
    src("src/core/test_main.cpp", +200)                  # the unit-test main
    b = cli.binaries_report(bin_dir, repo)
    assert b["stale"] == [] and b["newest_source"]["path"] == "src/gpu_xlat/backend/hlsl_emitter.cpp"
    src("src/telemetry/tool/vi_telemetry_probe.cpp", +100)  # only vi_telemetry_probe is built from it
    assert cli.binaries_report(bin_dir, repo)["stale"] == ["vi_telemetry_probe.exe"]
    src("src/tune/stats.cpp", +100)                      # vi_tune only
    src("src/gpu/device.cpp", +150)                      # refrender and hw_probe
    b = cli.binaries_report(bin_dir, repo)
    assert b["stale"] == ["vi_tune.exe", "refrender.exe", "hw_probe.exe", "vi_telemetry_probe.exe"]
    note = cli.binaries_note(b)
    assert "vi_tune.exe (src/tune/stats.cpp" in note and "refrender.exe (src/gpu/device.cpp" in note
