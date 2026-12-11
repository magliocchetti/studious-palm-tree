"""run_campaign.py driver: arguments, preflight, plan + ETA, idle wait, measurements, summary, publish."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import signal
import subprocess
import sys
import time
import traceback
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any, Callable

from . import measure, publish, quiet, records, winapi
from .measure import ALL_IDS, ESTIMATE_MIN, REQUIRED_BINARIES, RUNNERS, TITLES, Ctx, Stopped
from .records import Record, Redactor, utc_now
from .runner import Runner

EXIT_OK, EXIT_FAILED, EXIT_USAGE, EXIT_PUBLISH_REFUSED, EXIT_STOPPED = 0, 1, 2, 3, 130
SOURCE_SUFFIXES = {".cpp", ".c", ".h", ".hpp", ".hlsl", ".asm", ".cmake"}
COMPILED_SUFFIXES = {".cpp", ".c", ".h", ".hpp", ".hlsl", ".hlsli", ".asm", ".inc"}

# What each tool is compiled from, transitively (CMake link lists: tools/vi_tune -> src/tune -> capture, telemetry,
# procctl, runtime, core; src/refrender -> gpu, gpu_ext, runtime, core; tools/hw_probe -> runtime, gpu, gpu_ext and,
# when present, capture, telemetry, procctl; src/telemetry -> runtime, core). An incremental build relinks only the
# tools that depend on an edit, so a tool is stale when one of ITS sources is newer, never because of the newest file
# of the whole tree (e.g. a Track B edit in src/gpu_xlat rebuilds none of them). Third-party sources are pinned by hash
# and not scanned; CMake files are not scanned either (an edit that changes nothing rebuilds nothing).
BINARY_SOURCES: dict[str, tuple[str, ...]] = {
    "vi_tune.exe": ("tools/vi_tune", "src/tune", "src/capture", "src/telemetry", "src/procctl", "src/runtime",
                    "src/core"),
    "refrender.exe": ("src/refrender", "src/gpu", "src/gpu_ext", "src/runtime", "src/core"),
    "hw_probe.exe": ("tools/hw_probe", "src/runtime", "src/gpu", "src/gpu_ext", "src/capture", "src/telemetry",
                     "src/procctl", "src/core"),
    "vi_telemetry_probe.exe": ("src/telemetry", "src/runtime", "src/core"),
}
# Sources of OTHER executables inside those directories (add_executable in src/capture, src/runtime, src/telemetry
# and the vi_add_test main in src/core): only their own tool counts them.
OTHER_EXECUTABLE_SOURCES: dict[str, str | None] = {
    "src/capture/tool": None, "src/runtime/tools": None, "src/core/test_main.cpp": None,
    "src/telemetry/tool": "vi_telemetry_probe.exe",
}


# ---- arguments -----------------------------------------------------------------------------------------------------


def parse_only(text: str | None) -> list[str]:
    """'M2,m4, M10' -> ['M2', 'M4', 'M10'] in campaign order; ValueError on an unknown or empty id."""
    if text is None:
        return list(ALL_IDS)
    ids = [t.strip().upper() for t in text.split(",") if t.strip()]
    if not ids:
        raise ValueError("--only needs at least one id (M1..M10)")
    bad = [i for i in ids if i not in ALL_IDS]
    if bad:
        raise ValueError(f"--only: unknown id(s) {', '.join(bad)} (valid: {', '.join(ALL_IDS)})")
    return [i for i in ALL_IDS if i in ids]


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        prog="run_campaign.py",
        description="Phase 1 measurement campaign (M1-M8, M10; M9 is manual). Read-only preflight, then measurements "
                    "with the tools in build/release/bin. Raw output goes to runs/campaign/<run id>/.")
    ap.add_argument("--quick", action="store_true", help="smoke test: tiny frame counts, 2 blocks, ~5-10 min")
    ap.add_argument("--only", help="comma-separated ids, e.g. M2,M4 (default: all)")
    ap.add_argument("--out", type=Path, help="run directory (default runs/campaign/<run id>); must be new or empty")
    ap.add_argument("--idle-minutes", type=float, help="idle wait before measuring (default 10, --quick 0)")
    ap.add_argument("--publish", action="store_true",
                    help="copy summary.md/.json to docs/measurements/ (and M1's profile to config/) - refused unless "
                         "the run is quiet, full, complete, without failures, on a clean tree with fresh binaries")
    ap.add_argument("--allow-power-mode", action="store_true",
                    help="OA-11 opt-in for M7: re-set the CURRENT user power mode through vi_tune to learn whether "
                         "the set call needs elevation (journaled and restored; never elevates)")
    ap.add_argument("--bin-dir", type=Path, help=argparse.SUPPRESS)  # tests / alternative build trees
    return ap


def parse_args(argv: list[str] | None, repo: Path) -> argparse.Namespace:
    ap = build_parser()
    a = ap.parse_args(argv)
    try:
        a.ids = parse_only(a.only)
    except ValueError as e:
        ap.error(str(e))
    if a.idle_minutes is None:
        a.idle_minutes = 0.0 if a.quick else float(quiet.QUIET_IDLE_MINUTES)
    if a.idle_minutes < 0 or a.idle_minutes > 240:
        ap.error("--idle-minutes must be in [0, 240]")
    a.mode = "quick" if a.quick else "full"
    a.bin_dir = (a.bin_dir or repo / "build" / "release" / "bin").resolve()
    return a


def run_id(now: datetime | None = None) -> str:
    now = now or datetime.now(timezone.utc)
    return "campaign-" + now.strftime("%Y%m%d-%H%M%SZ")


# ---- preflight pieces ----------------------------------------------------------------------------------------------


def git_info(repo: Path) -> dict:
    def git(*args: str) -> str | None:
        try:
            p = subprocess.run(["git", *args], cwd=repo, capture_output=True, text=True, timeout=60, check=False)
        except (OSError, subprocess.TimeoutExpired):
            return None
        return p.stdout if p.returncode == 0 else None

    head = git("rev-parse", "HEAD")
    status = git("status", "--porcelain")
    dirty_files = [ln[3:] for ln in (status or "").splitlines() if ln.strip()]
    return {"git_commit": head.strip() if head else None, "dirty": bool(dirty_files) if status is not None else None,
            "dirty_files": len(dirty_files), "dirty_paths": dirty_files[:50]}


def file_info(p: Path) -> dict:
    st = p.stat()
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return {"name": p.name, "mtime_utc": datetime.fromtimestamp(st.st_mtime, timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "size": st.st_size, "sha256": h.hexdigest(), "_mtime": st.st_mtime}


def newest_source(repo: Path) -> dict | None:
    """The newest C++/HLSL/MASM/CMake source under src/ and tools/ (what the binaries are built from)."""
    best: tuple[float, Path] | None = None
    for root in (repo / "src", repo / "tools"):
        if not root.is_dir():
            continue
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = [d for d in dirnames if d not in ("__pycache__",)]
            for fn in filenames:
                p = Path(dirpath) / fn
                if p.suffix.lower() in SOURCE_SUFFIXES or fn == "CMakeLists.txt":
                    m = p.stat().st_mtime
                    if best is None or m > best[0]:
                        best = (m, p)
    if not best:
        return None
    return {"path": best[1].relative_to(repo).as_posix(),
            "mtime_utc": datetime.fromtimestamp(best[0], timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "_mtime": best[0]}


def newest_own_source(repo: Path, binary: str) -> dict | None:
    """The newest compiled source among BINARY_SOURCES[binary] (other executables' own sources left out)."""
    skip = [p for p, owner in OTHER_EXECUTABLE_SOURCES.items() if owner != binary]
    best: tuple[float, str] | None = None
    for rel in BINARY_SOURCES.get(binary, ()):
        root = repo / rel
        if not root.is_dir():
            continue
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames[:] = [d for d in dirnames if d != "__pycache__"]
            for fn in filenames:
                p = Path(dirpath) / fn
                if p.suffix.lower() not in COMPILED_SUFFIXES:
                    continue
                relp = p.relative_to(repo).as_posix()
                if any(relp == s or relp.startswith(s + "/") for s in skip):
                    continue
                m = p.stat().st_mtime
                if best is None or m > best[0]:
                    best = (m, relp)
    if not best:
        return None
    return {"path": best[1], "mtime_utc": datetime.fromtimestamp(best[0], timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "_mtime": best[0]}


def binaries_report(bin_dir: Path, repo: Path) -> dict:
    missing = [b for b in REQUIRED_BINARIES if not (bin_dir / b).is_file()]
    if missing:
        return {"missing": missing}
    infos = [file_info(bin_dir / b) for b in REQUIRED_BINARIES]
    stale = []
    for i in infos:
        own = newest_own_source(repo, i["name"])
        i["newest_own_source"] = {k: v for k, v in own.items() if not k.startswith("_")} if own else None
        if own and own["_mtime"] > i["_mtime"]:
            stale.append(i["name"])
    src = newest_source(repo)  # informational: the newest source file of the whole tree
    return {"missing": [], "binaries": [{k: v for k, v in i.items() if not k.startswith("_")} for i in infos],
            "newest_source": {k: v for k, v in (src or {}).items() if not k.startswith("_")} or None,
            "stale": stale,
            "stale_rule": "a tool is stale when one of the sources it is compiled from is newer than it "
                          "(tools/campaign/campaign_lib/cli.py BINARY_SOURCES)"}


def binaries_note(b: dict) -> str:
    ts = sorted({x["mtime_utc"] for x in b.get("binaries", [])})
    span = f"{ts[0]} .. {ts[-1]}" if ts else "n/a"
    s = f"{len(b.get('binaries', []))} tools, built {span} UTC (source: `preflight/binaries.json`)"
    if b.get("stale"):
        own = {x["name"]: x.get("newest_own_source") or {} for x in b.get("binaries", [])}
        s += "; OLDER than their own sources: " + ", ".join(
            f"{n} ({own[n].get('path')}, {own[n].get('mtime_utc')})" for n in b["stale"])
    return s


def sample_busy(win: Any, seconds: float, stop: Callable[[], bool], sleep: Callable[[float], None],
                log: Callable[[str], None] | None = None, clock: Callable[[], float] = time.monotonic) -> float | None:
    """Mean system CPU busy share over `seconds` (GetSystemTimes), printing a countdown once a minute."""
    t0 = win.system_times()
    end = clock() + seconds
    next_note = clock() + 60
    while clock() < end and not stop():
        sleep(min(1.0, max(0.0, end - clock())))
        if log and clock() >= next_note:
            log(f"  idle wait: {max(0.0, end - clock()) / 60:.1f} min left")
            next_note += 60
    return win.busy_fraction(t0, win.system_times())


# ---- the run -------------------------------------------------------------------------------------------------------


class Campaign:
    def __init__(self, args: argparse.Namespace, repo: Path, *, runner_factory=Runner, win: Any = winapi,
                 sleep: Callable[[float], None] = time.sleep, clock: Callable[[], float] = time.monotonic,
                 out: Any = sys.stdout, python: str = sys.executable,
                 now: Callable[[], datetime] = lambda: datetime.now(timezone.utc)):
        self.a, self.repo, self.win, self.sleep, self.out, self.python = args, repo, win, sleep, out, python
        self.clock = clock
        self.started_dt = now()
        self.run_id = run_id(self.started_dt)
        self.run_dir = (args.out or repo / "runs" / "campaign" / self.run_id).resolve()
        self.stop_flag = False
        self.runner_factory = runner_factory
        self.log_path: Path | None = None
        self.redactor = Redactor([(self.run_dir, "<run>"), (args.bin_dir, "<bin>"), (repo, "<repo>"),
                                  (os.environ.get("TEMP"), "<temp>"), (os.environ.get("LOCALAPPDATA"), "<localappdata>"),
                                  (os.environ.get("USERPROFILE"), "<home>")])

    # -- logging / stop --
    def log(self, msg: str) -> None:
        line = f"[{datetime.now().strftime('%H:%M:%S')}] {msg}"
        print(line, file=self.out, flush=True)
        if self.log_path:
            with open(self.log_path, "a", encoding="utf-8") as f:
                f.write(self.redactor.text(line) + "\n")

    def shown(self, p: Path) -> str:
        """A path for the console and campaign.log: repo-relative when inside the repo (the owner must find the run
        directory; no personal data), otherwise redacted."""
        try:
            return Path(p).resolve().relative_to(self.repo.resolve()).as_posix()
        except ValueError:
            return self.redactor.text(str(p))

    def stop(self) -> bool:
        return self.stop_flag

    def request_stop(self, *_: Any) -> None:
        if not self.stop_flag:
            self.stop_flag = True
            print("\ncampaign: stop requested - finishing the current step, then writing the summary "
                  "(the running child is never killed)", file=self.out, flush=True)
        else:
            print("campaign: already stopping", file=self.out, flush=True)

    # -- main --
    def run(self) -> int:
        a = self.a
        bins = binaries_report(a.bin_dir, self.repo)
        if bins["missing"]:
            print(f"run_campaign: missing in {self.shown(a.bin_dir)}: {', '.join(bins['missing'])}\n"
                  "build first: .venv/Scripts/python.exe -I tools/devenv.py build release", file=self.out)
            return EXIT_USAGE
        if self.run_dir.exists() and any(self.run_dir.iterdir()):
            print(f"run_campaign: {self.shown(self.run_dir)} exists and is not empty: choose a new --out",
                  file=self.out)
            return EXIT_USAGE
        # The handler is installed before the preflight, so a Ctrl+C there also ends in a written summary (every
        # measurement then skipped) instead of a KeyboardInterrupt traceback.
        old_int = signal.signal(signal.SIGINT, self.request_stop)
        old_brk = signal.signal(signal.SIGBREAK, self.request_stop) if hasattr(signal, "SIGBREAK") else None
        try:
            return self._run(bins)
        finally:
            signal.signal(signal.SIGINT, old_int)
            if old_brk is not None:
                signal.signal(signal.SIGBREAK, old_brk)

    def _run(self, bins: dict) -> int:
        a = self.a
        (self.run_dir / "preflight").mkdir(parents=True, exist_ok=True)
        self.log_path = self.run_dir / "campaign.log"
        self.log(f"run {self.run_id} ({a.mode}) -> {self.shown(self.run_dir)}")
        pf = self.run_dir / "preflight"
        (pf / "binaries.json").write_text(json.dumps(bins, indent=2) + "\n", encoding="utf-8")
        if bins["stale"]:
            self.log("WARNING: build/release/bin is older than its sources (" + binaries_note(bins) + "); the run "
                     "measures the binaries as built - rebuild before a run you want to publish")

        # Preflight: read-only.
        repo_info = git_info(self.repo)
        (pf / "git.json").write_text(json.dumps(repo_info, indent=2) + "\n", encoding="utf-8")
        runner = self.runner_factory(dict(os.environ), self.repo)
        doctor, doctor_err = self._json_tool(runner, [str(a.bin_dir / "vi_tune.exe"), "doctor", "--json"], pf, "doctor")
        tenv, _ = self._json_tool(runner, [str(a.bin_dir / "vi_telemetry_probe.exe"), "--env"], pf, "telemetry_env")
        power = self.win.power_status()
        mem = self.win.memory_status()
        (pf / "power_status.json").write_text(json.dumps({"power": power, "memory": mem}, indent=2) + "\n",
                                              encoding="utf-8")

        ids = a.ids
        est = ESTIMATE_MIN[a.mode]
        total = a.idle_minutes + sum(est.get(i, 0) for i in ids)
        self.log("plan:")
        for i in ids:
            self.log(f"  {i:>3}  ~{est.get(i, 0):4.1f} min  {TITLES[i]}")
        eta = datetime.now() + timedelta(minutes=total)
        self.log(f"idle wait {a.idle_minutes:g} min; estimated total {total:.0f} min, ETA ~{eta.strftime('%H:%M')} "
                 "local (estimate). Ctrl+C stops after the current step and still writes the summary.")
        return self._measure_and_report(runner, ids, repo_info, bins, doctor, doctor_err, tenv, power)

    def _json_tool(self, runner: Runner, argv: list[str], pf: Path, name: str) -> tuple[dict | None, str | None]:
        r = runner.run(argv, log_dir=pf, name=name, timeout_s=300)
        try:
            doc = json.loads(r.stdout())
        except ValueError:
            return None, f"exit {r.exit_code}, no JSON"
        (pf / f"{name}.json").write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
        return doc, None

    def _measure_and_report(self, runner, ids, repo_info, bins, doctor, doctor_err, tenv, power) -> int:
        a, pf = self.a, self.run_dir / "preflight"
        if a.idle_minutes > 0:
            self.log(f"idle wait: {a.idle_minutes:g} min (leave the machine alone; Ctrl+C to stop)")
        busy = sample_busy(self.win, a.idle_minutes * 60 if a.idle_minutes > 0 else 3.0, self.stop, self.sleep,
                           self.log, self.clock)
        procs = self.win.process_list()
        verdict = quiet.classify(mode=a.mode, processes=procs, power=power, doctor=doctor, doctor_error=doctor_err,
                                 idle_minutes=a.idle_minutes, idle_busy=busy, exclude_pids={os.getpid()})
        (pf / "quiet.json").write_text(json.dumps(verdict, indent=2) + "\n", encoding="utf-8")
        self.log(f"preflight: {quiet.banner(a.mode, verdict['quiet'])}")
        for r in verdict["reasons"]:
            self.log(f"  - {r}")
        if a.publish:  # say it now, not only after an hour of measuring
            known = publish.refusal_reasons({"mode": a.mode, "quiet": verdict, "repo": repo_info,
                                             "binaries_stale": bool(bins.get("stale"))}, "", "")
            if known:
                self.log("note: --publish will be refused at the end of this run: " + "; ".join(known))

        child_env = dict(os.environ)
        child_env["VI_DATA_DIR"] = str(self.run_dir / "data")
        ctx = Ctx(repo=self.repo, bin_dir=a.bin_dir, run_dir=self.run_dir, mode=a.mode,
                  runner=self.runner_factory(child_env, self.repo), win=self.win, log=self.log, stop=self.stop,
                  python=self.python, allow_power_mode=a.allow_power_mode, quiet=verdict["quiet"], doctor=doctor,
                  sleep=self.sleep, child_env=child_env, clock=self.clock)
        measure.write_campaign_manifest(ctx)  # games/refrender.json: the --no-activate copy every vi_tune call uses

        recs: list[Record] = []
        t_start = time.monotonic()
        for mid in ids:
            rec = Record(mid, TITLES[mid], self.run_dir, verdict["quiet"], self.redactor)
            recs.append(rec)
            if self.stop():
                rec.notes.append("not run: stopped by the owner (Ctrl+C)")
                rec.finish("skipped")
                continue
            left = sum(ESTIMATE_MIN[a.mode].get(i, 0) for i in ids[ids.index(mid):])
            self.log(f"[{mid}] {TITLES[mid]} (elapsed {(time.monotonic() - t_start) / 60:.1f} min, ~{left:.0f} min "
                     "left)")
            try:
                status = RUNNERS[mid](ctx, rec)
            except Stopped:
                rec.notes.append("stopped by the owner (Ctrl+C) during this measurement; partial raw files are kept")
                status = "skipped"
            except Exception as e:  # a measurement bug must not lose the other records
                rec.notes.append(f"internal error: {type(e).__name__}: {e}")
                (rec.dir).mkdir(parents=True, exist_ok=True)
                (rec.dir / "traceback.txt").write_text(traceback.format_exc(), encoding="utf-8")
                rec.raw(rec.dir / "traceback.txt")
                status = "failed"
            rec.finish(status)
            rec.dir.mkdir(parents=True, exist_ok=True)
            (rec.dir / "record.json").write_text(json.dumps(rec.to_json(), indent=2) + "\n", encoding="utf-8")
            self.log(f"[{mid}] {status}")

        # Post-run: apps that started during the run make it NOT QUIET too.
        appeared = quiet.new_noise(verdict["noisy_processes"], self.win.process_list(), {os.getpid()})
        if appeared:
            verdict["reasons"].append("started during the run: " + ", ".join(appeared))
            verdict["quiet"] = False
        for rec in recs:
            rec.quiet = verdict["quiet"]
        summary = self._summary(recs, repo_info, bins, doctor, tenv, power, verdict)
        text_json = json.dumps(summary, indent=2) + "\n"
        (self.run_dir / "summary.json").write_text(text_json, encoding="utf-8")
        sections = {m["id"]: measure.section_lines(m) for m in summary["measurements"]}
        text_md = self.redactor.text(records.render_markdown(summary, sections))
        (self.run_dir / "summary.md").write_text(text_md, encoding="utf-8")
        self.log(f"summary: {self.shown(self.run_dir / 'summary.md')} [{summary['banner']}]")
        for m in summary["measurements"]:
            self.log(f"  {m['id']:>3} {m['status']}")

        code = EXIT_STOPPED if self.stop() else (EXIT_FAILED if any(r.status == "failed" for r in recs) else EXIT_OK)
        if a.publish:
            prof = publish.m1_profile(summary, self.run_dir)
            # The M1 profile is published too (config/hardware_profile.json): it is scanned with the summary.
            scanned = text_md + text_json + (prof.read_text(encoding="utf-8", errors="replace") if prof else "")
            reasons = publish.refusal_reasons(summary, scanned, winapi.username())
            if reasons:
                self.log("PUBLISH REFUSED:")
                for r in reasons:
                    self.log(f"  - {r}")
                return EXIT_PUBLISH_REFUSED
            written = publish.publish(summary, self.run_dir, self.repo)
            if prof:
                shutil.copyfile(prof, self.repo / "config" / "hardware_profile.json")
                rp = ctx.runner.run([self.python, "-I", str(self.repo / "tools" / "hw_probe" / "render_profile.py")],
                                    log_dir=self.run_dir / "publish", name="render_profile", timeout_s=300)
                written += ["config/hardware_profile.json"] + (["docs/HARDWARE_PROFILE.md"] if rp.exit_code == 0 else [])
                if rp.exit_code != 0:
                    self.log("render_profile.py failed: docs/HARDWARE_PROFILE.md was not regenerated")
                    code = EXIT_FAILED
            self.log("published: " + ", ".join(written))
        return code

    def _summary(self, recs, repo_info, bins, doctor, tenv, power, verdict) -> dict:
        env = (tenv or {}).get("environment") or {}
        s = {
            "schema": records.SUMMARY_SCHEMA, "run_id": self.run_id, "mode": self.a.mode,
            "banner": quiet.banner(self.a.mode, verdict["quiet"]),
            "started_utc": self.started_dt.strftime("%Y-%m-%dT%H:%M:%SZ"), "ended_utc": utc_now(),
            "stopped_by_owner": self.stop(),
            "options": {"only": self.a.ids, "idle_minutes": self.a.idle_minutes,
                        "allow_power_mode": self.a.allow_power_mode, "publish": self.a.publish},
            "quiet": verdict, "repo": {k: v for k, v in repo_info.items() if k != "dirty_paths"},
            "binaries": bins.get("binaries"), "binaries_stale": bool(bins.get("stale")),
            "newest_source": bins.get("newest_source"), "binaries_note": binaries_note(bins),
            "environment": {"os_version": (env.get("os") or {}).get("version"), "driver": env.get("umd_version"),
                            "adapter": env.get("adapter_description"), "hags": env.get("hags"),
                            "ac_online": (power or {}).get("ac_online"),
                            "effective_power_mode": ((doctor or {}).get("power") or {}).get("effective_power_mode"),
                            "displays": env.get("displays")},
            "measurements": [r.to_json() for r in recs],
        }
        return self.redactor.value(s)


def main(argv: list[str] | None = None, repo: Path | None = None) -> int:
    repo = (repo or Path(__file__).resolve().parents[3]).resolve()
    args = parse_args(argv, repo)
    return Campaign(args, repo).run()
