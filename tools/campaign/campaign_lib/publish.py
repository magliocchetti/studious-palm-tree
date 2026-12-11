"""The --publish gate: results reach docs/measurements/ (and M1's profile reaches config/hardware_profile.json) only
from a quiet, full (non --quick), complete run with no failed measurement, on a clean tree whose binaries are not older
than their sources, and only when the published text holds no user name or absolute user path."""
from __future__ import annotations

import re
import shutil
from pathlib import Path


def refusal_reasons(summary: dict, published_text: str, user: str) -> list[str]:
    reasons: list[str] = []
    if summary.get("mode") == "quick":
        reasons.append("this is a --quick (SMOKE) run: tiny frame counts, never a result")
    if not (summary.get("quiet") or {}).get("quiet"):
        reasons.append("the run is NOT QUIET: " + "; ".join((summary.get("quiet") or {}).get("reasons") or ["?"]))
    failed = [m["id"] for m in summary.get("measurements", []) if m.get("status") == "failed"]
    if failed:
        reasons.append("failed measurement(s): " + ", ".join(failed))
    if summary.get("stopped_by_owner"):
        reasons.append("the run was stopped with Ctrl+C before it completed")
    repo = summary.get("repo") or {}
    if repo.get("git_commit") is None:
        reasons.append("the git commit is unknown")
    elif repo.get("dirty"):
        reasons.append("the working tree was dirty when the run started (results must map to one commit)")
    if summary.get("binaries_stale"):
        reasons.append("build/release/bin is older than its sources: rebuild, then run again")
    if user and len(user) >= 3 and re.search(re.escape(user), published_text, re.IGNORECASE):
        reasons.append("the text to publish (summary or M1 profile) contains the user name: refusing to publish "
                       "personal data")
    if re.search(r"[A-Za-z]:[\\/]+Users[\\/]", published_text):
        reasons.append("the text to publish (summary or M1 profile) contains an absolute user path")
    return reasons


def published_name(summary: dict) -> str:
    """docs/measurements/<date>_<id>: the run's UTC start date and its run id."""
    return f"{summary['started_utc'][:10]}_{summary['run_id']}"


def publish(summary: dict, run_dir: Path, repo: Path) -> list[str]:
    """Copies summary.md/.json; returns the repo-relative paths written."""
    dest = repo / "docs" / "measurements"
    dest.mkdir(parents=True, exist_ok=True)
    name = published_name(summary)
    written = []
    for ext in ("md", "json"):
        target = dest / f"{name}.{ext}"
        if target.exists():
            raise FileExistsError(f"docs/measurements/{target.name} already exists")
        shutil.copyfile(run_dir / f"summary.{ext}", target)
        written.append(f"docs/measurements/{target.name}")
    return written


def m1_profile(summary: dict, run_dir: Path) -> Path | None:
    """The run's regenerated full hardware profile, when M1 produced a publishable one."""
    for m in summary.get("measurements", []):
        if m.get("id") == "M1" and m.get("status") == "measured" and (m.get("results") or {}).get("publishable_profile"):
            p = run_dir / "M1" / "hardware_profile.json"
            return p if p.exists() else None
    return None
