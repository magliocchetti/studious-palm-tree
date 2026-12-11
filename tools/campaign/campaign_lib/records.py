"""Measurement records, path redaction and the run summary (summary.json + summary.md).

A record is {id, title, status, quiet, started, ended, commands [{argv, exit_code, seconds}], results, raw_files,
notes}; status is one of measured | skipped | failed | not_measurable. raw_files are relative to the run directory and
every number printed in summary.md names the raw file it came from (docs/measurements/README.md).
"""
from __future__ import annotations

import json
import math
import re
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

STATUSES = ("measured", "skipped", "failed", "not_measurable")
SUMMARY_SCHEMA = "studious-palm-tree/campaign_summary/1"


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


class Redactor:
    """Replaces absolute paths (run dir, bin dir, repo, home, temp) with tokens, in both slash styles and any case,
    so records stay publishable (CLAUDE.md: no personal data in committed files)."""

    def __init__(self, pairs: list[tuple[Path | str | None, str]]):
        self.rules: list[tuple[re.Pattern, str]] = []
        for prefix, token in pairs:
            if not prefix:
                continue
            s = str(prefix).rstrip("\\/")
            if len(s) < 3:
                continue
            for form in {s, s.replace("\\", "/"), s.replace("/", "\\"), s.replace("\\", "\\\\")}:
                self.rules.append((re.compile(re.escape(form), re.IGNORECASE), token))
        self.rules.sort(key=lambda r: -len(r[0].pattern))  # longest prefix first (the run dir lives in the repo)

    def text(self, s: str) -> str:
        for pat, token in self.rules:
            s = pat.sub(token, s)
        return s

    def value(self, v: Any) -> Any:
        if isinstance(v, str):
            return self.text(v)
        if isinstance(v, list):
            return [self.value(x) for x in v]
        if isinstance(v, dict):
            return {k: self.value(x) for k, x in v.items()}
        return v


class Record:
    def __init__(self, mid: str, title: str, run_dir: Path, quiet: bool, redactor: Redactor):
        self.id, self.title = mid, title
        self.run_dir = run_dir
        self.dir = run_dir / mid
        self.quiet = quiet
        self.redactor = redactor
        self.status = "skipped"
        self.started = utc_now()
        self.ended: str | None = None
        self.commands: list[dict] = []
        self.results: dict[str, Any] = {}
        self.raw_files: list[str] = []
        self.notes: list[str] = []

    def add_command(self, r) -> None:
        self.commands.append({"argv": [self.redactor.text(str(a)) for a in r.argv], "exit_code": r.exit_code,
                              "seconds": round(r.seconds, 3)})
        for p in (r.stdout_path, r.stderr_path):
            if p and Path(p).exists() and Path(p).stat().st_size > 0:
                self.raw(p)
        if r.timed_out:
            self.notes.append(f"{Path(str(r.argv[0])).name} hit the campaign timeout and was terminated (own child)")
        if r.error:
            self.notes.append(self.redactor.text(r.error))

    def raw(self, path: Path | str) -> str:
        """Registers a raw file and returns its run-relative name (the reference summary.md prints)."""
        p = Path(path)
        try:
            rel = p.resolve().relative_to(self.run_dir.resolve()).as_posix()
        except ValueError:
            rel = self.redactor.text(str(p))
        if rel not in self.raw_files:
            self.raw_files.append(rel)
        return rel

    def write_json(self, name: str, data: Any) -> str:
        p = self.dir / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps(data, indent=2, sort_keys=False, default=str) + "\n", encoding="utf-8")
        return self.raw(p)

    def finish(self, status: str) -> None:
        assert status in STATUSES, status
        self.status = status
        self.ended = utc_now()

    def to_json(self) -> dict:
        return self.redactor.value({
            "id": self.id, "title": self.title, "status": self.status, "quiet": self.quiet, "started": self.started,
            "ended": self.ended or utc_now(), "commands": self.commands, "results": _clean(self.results),
            "raw_files": sorted(self.raw_files), "notes": self.notes})


def _clean(v: Any) -> Any:
    """NaN/inf -> None (strict JSON)."""
    if isinstance(v, float) and not math.isfinite(v):
        return None
    if isinstance(v, dict):
        return {k: _clean(x) for k, x in v.items()}
    if isinstance(v, (list, tuple)):
        return [_clean(x) for x in v]
    return v


# ---- summary.md ----------------------------------------------------------------------------------------------------


def fmt(v: Any, digits: int = 3) -> str:
    if v is None:
        return "n/a"
    if isinstance(v, bool):
        return "yes" if v else "no"
    if isinstance(v, int):
        return str(v)
    if isinstance(v, float):
        if not math.isfinite(v):
            return "n/a"
        return f"{v:.{digits}f}"
    return str(v)


def fmt_hl(p: dict | None, unit: str = "", digits: int = 3) -> str:
    """'+1.234 [lo, hi] (93.75 %, n = 6, p = 0.031)' for a stats.paired() result."""
    if not p or not p.get("pairs"):
        return "n/a (no complete pair)"
    hl = p["hodges_lehmann"]
    u = f" {unit}" if unit else ""
    ci = (f"[{fmt(hl['lo'], digits)}, {fmt(hl['hi'], digits)}] ({100 * hl['confidence']:.2f} % exact)"
          if hl.get("interval") else "no interval at this n")
    return (f"{hl['shift']:+.{digits}f}{u}, {ci}, n = {p['pairs']}, sign-flip p = {fmt(p['sign_flip_p'], 4)} "
            f"(smallest attainable {fmt(p['min_attainable_p'], 4)})")


def render_markdown(summary: dict, sections: dict[str, list[str]]) -> str:
    """summary.md: banner, run facts, preflight, then one section per measurement (lines from `sections`)."""
    b = summary["banner"]
    lines = [f"# Measurement campaign {summary['run_id']}", ""]
    if b == "QUIET":
        lines.append("> **QUIET** - the preflight found no reason against a quiet machine (OA-6).")
    elif b == "SMOKE":
        lines.append("> **SMOKE** (--quick): tiny frame counts and 2 blocks; a functional check of the campaign, "
                     "never a result.")
    else:
        lines.append("> **NOT QUIET** - these numbers describe a busy machine and are never published as results.")
    for r in summary["quiet"]["reasons"]:
        lines.append(f"> - {r}")
    lines += ["", "| | |", "|---|---|",
              f"| mode | {summary['mode']} |",
              f"| started / ended (UTC) | {summary['started_utc']} / {summary['ended_utc']} |",
              f"| git commit | `{summary['repo'].get('git_commit') or 'unknown'}`"
              f"{' (dirty working tree: ' + str(summary['repo'].get('dirty_files')) + ' path(s))' if summary['repo'].get('dirty') else ''} |",
              f"| binaries | {summary['binaries_note']} |",
              f"| OS / driver | {summary['environment'].get('os_version') or 'n/a'} / "
              f"{summary['environment'].get('driver') or 'n/a'} (source: `preflight/telemetry_env.json`) |",
              f"| power | AC {fmt(summary['environment'].get('ac_online'))}, effective power mode "
              f"{summary['environment'].get('effective_power_mode') or 'n/a'} (source: `preflight/doctor.json`) |",
              f"| stopped by Ctrl+C | {fmt(summary['stopped_by_owner'])} |", ""]
    if summary["quiet"]["caveats"]:
        lines += ["Caveats (do not change the verdict):", ""]
        lines += [f"- {c}" for c in summary["quiet"]["caveats"]]
        lines.append("")
    lines += ["## Measurements", "", "| id | title | status |", "|---|---|---|"]
    for m in summary["measurements"]:
        lines.append(f"| {m['id']} | {m['title']} | {m['status']} |")
    lines.append("")
    for m in summary["measurements"]:
        lines += [f"## {m['id']} - {m['title']}", "", f"Status: **{m['status']}**.", ""]
        lines += sections.get(m["id"], [])
        if m["notes"]:
            lines += ["", "Notes:", ""] + [f"- {n}" for n in m["notes"]]
        if m["raw_files"]:
            lines += ["", "Raw files: " + ", ".join(f"`{f}`" for f in m["raw_files"][:12]) +
                      (f" and {len(m['raw_files']) - 12} more (see summary.json)" if len(m["raw_files"]) > 12 else "")]
        lines.append("")
    return "\n".join(lines).rstrip() + "\n"
