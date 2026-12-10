#!/usr/bin/env python3
"""Generate or verify config/pm_subset.lock.json, the sha256 manifest of the PresentMon files vi_capture stages.

vi_capture compiles a small, pinned subset of Intel's MIT-licensed PresentMon (PresentData + the metrics
calculator) from third_party/GameTechDev__PresentMon. src/capture/cmake/ViPresentData.cmake copies exactly the
files selected by SELECTION (written into the lock as "selection") into <build>/pm_subset at configure time and
refuses to configure (FATAL_ERROR) when the selected set or any staged file's sha256 differs from the lock.

Usage (stdlib only, always run isolated):
    .venv/Scripts/python.exe -I src/capture/tools/pm_subset_lock.py --check    # verify the tree against the lock
    .venv/Scripts/python.exe -I src/capture/tools/pm_subset_lock.py --update   # rewrite the lock for review

--update never runs automatically: a changed upstream file has to be reviewed (git diff of the lock plus the
upstream change itself) before the new hashes are committed. Exit codes: 0 ok, 1 mismatch, 2 usage/IO error.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
UPSTREAM_REL = "third_party/GameTechDev__PresentMon"
LOCK_REL = "config/pm_subset.lock.json"

# Release pinned by owner approval OA-2 (security/DEPENDENCY_AUDIT.md section 5.1): tag v2.6.1.
PINNED_TAG = "v2.6.1"
PINNED_COMMIT = "95d0312ab564d89f4b98278a3501ba347259f6cb"

# The subset of docs/PHASE1_DESIGN.md "capture" (1), adapted to v2.6.1. Globs are NON-recursive and match
# files only (CMake: file(GLOB LIST_DIRECTORIES false); here: Path.glob + is_file()). FrameMetricsMemberMap.h
# is excluded because it needs the PresentMon service API (PresentMonAPI2/PresentMonAPI.h). log/Log.h,
# Exception.h, str/String.h and PrecisionWaiter.h are NOT taken from upstream: vi_capture overlays its own
# shims (src/capture/pm_shim) so the vendored code has no dependency on the PresentMon logging/service stack.
SELECTION = {
    "globs": [
        "PresentData/*.cpp",
        "PresentData/*.hpp",
        "PresentData/*.h",
        "PresentData/ETW/*",
        "IntelPresentMon/CommonUtilities/mc/*",
    ],
    "files": [
        "LICENSE.txt",
        "IntelPresentMon/CommonUtilities/Hash.h",
        "IntelPresentMon/CommonUtilities/Hash.cpp",
        "IntelPresentMon/CommonUtilities/Meta.h",
        "IntelPresentMon/CommonUtilities/SampleStatistics.h",
        "IntelPresentMon/CommonUtilities/Qpc.h",
        "IntelPresentMon/CommonUtilities/Qpc.cpp",
        "IntelPresentMon/CommonUtilities/Math.h",
        "IntelPresentMon/CommonUtilities/cnr/FixedVector.h",
        "IntelPresentMon/CommonUtilities/win/WinAPI.h",
    ],
    "exclude": [
        "IntelPresentMon/CommonUtilities/mc/FrameMetricsMemberMap.h",
    ],
}


class LockError(Exception):
    """Usage or IO problem (exit code 2)."""


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 16), b""):
            h.update(block)
    return h.hexdigest()


def select_files(root: Path, selection: dict) -> list[str]:
    """Relative POSIX paths of the selected upstream files (sorted, unique)."""
    chosen: set[str] = set()
    for pattern in selection["globs"]:
        for p in root.glob(pattern):
            if p.is_file():
                chosen.add(p.relative_to(root).as_posix())
    for rel in selection["files"]:
        p = root / rel
        if not p.is_file():
            raise LockError(f"selected file is missing upstream: {rel}")
        chosen.add(rel)
    for rel in selection["exclude"]:
        chosen.discard(rel)
    return sorted(chosen)


def head_commit(root: Path) -> str | None:
    """Commit of the promoted clone read from .git/HEAD (detached) or the ref it names; None if unknown."""
    git = root / ".git"
    try:
        head = (git / "HEAD").read_text(encoding="ascii").strip()
    except OSError:
        return None
    if not head.startswith("ref:"):
        return head
    ref = head[4:].strip()
    try:
        return (git / ref).read_text(encoding="ascii").strip()
    except OSError:
        pass
    try:
        for line in (git / "packed-refs").read_text(encoding="ascii").splitlines():
            parts = line.split()
            if len(parts) == 2 and parts[1] == ref:
                return parts[0]
    except OSError:
        pass
    return None


def build_lock(root: Path) -> dict:
    files = select_files(root, SELECTION)
    return {
        "schema": 1,
        "description": (
            "sha256 of every PresentMon file vi_capture stages into <build>/pm_subset "
            "(src/capture/cmake/ViPresentData.cmake: FATAL_ERROR on any difference). Regenerate only after "
            "reviewing the upstream change: .venv/Scripts/python.exe -I src/capture/tools/pm_subset_lock.py --update"
        ),
        "upstream": {
            "repository": "https://github.com/GameTechDev/PresentMon",
            "path": UPSTREAM_REL,
            "tag": PINNED_TAG,
            "commit": PINNED_COMMIT,
            "license": "MIT (LICENSE.txt, Copyright (C) 2017-2024 Intel Corporation)",
        },
        "selection": SELECTION,
        "files": {rel: sha256_file(root / rel) for rel in files},
    }


def write_atomic(path: Path, text: str) -> None:
    fd, tmp = tempfile.mkstemp(prefix=path.name + ".", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def compare(lock: dict, fresh: dict) -> list[str]:
    problems: list[str] = []
    if lock.get("selection") != fresh["selection"]:
        problems.append("selection rules differ from this script's SELECTION")
    if lock.get("upstream", {}).get("commit") != fresh["upstream"]["commit"]:
        problems.append("upstream.commit differs from the pinned commit")
    old = lock.get("files", {})
    new = fresh["files"]
    if not isinstance(old, dict):
        return problems + ["'files' must be an object"]
    for rel in sorted(set(old) - set(new)):
        problems.append(f"locked but no longer selected upstream: {rel}")
    for rel in sorted(set(new) - set(old)):
        problems.append(f"selected upstream but not locked: {rel}")
    for rel in sorted(set(old) & set(new)):
        if old[rel] != new[rel]:
            problems.append(f"sha256 mismatch: {rel}")
    return problems


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="verify the upstream tree against the lock")
    mode.add_argument("--update", action="store_true", help="rewrite the lock from the upstream tree")
    ap.add_argument("--repo", type=Path, default=REPO, help=argparse.SUPPRESS)
    args = ap.parse_args(argv)

    root = args.repo / UPSTREAM_REL
    lock_path = args.repo / LOCK_REL
    try:
        if not (root / "PresentData").is_dir():
            raise LockError(f"{UPSTREAM_REL} is not present (vendor_intake promotes it)")
        commit = head_commit(root)
        if commit != PINNED_COMMIT:
            raise LockError(f"{UPSTREAM_REL} HEAD is {commit!r}, expected the pinned {PINNED_TAG} commit {PINNED_COMMIT}")
        fresh = build_lock(root)
        if args.update:
            write_atomic(lock_path, json.dumps(fresh, indent=2, sort_keys=False) + "\n")
            print(f"wrote {LOCK_REL}: {len(fresh['files'])} files from {PINNED_TAG} ({PINNED_COMMIT[:8]})")
            return 0
        try:
            lock = json.loads(lock_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as e:
            raise LockError(f"cannot read {LOCK_REL}: {e}") from e
        problems = compare(lock, fresh)
        if problems:
            for p in problems:
                print(f"MISMATCH: {p}")
            return 1
        print(f"OK: {len(fresh['files'])} files match {LOCK_REL} ({PINNED_TAG}, {PINNED_COMMIT[:8]})")
        return 0
    except LockError as e:
        print(f"error: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
