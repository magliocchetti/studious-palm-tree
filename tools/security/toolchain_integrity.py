#!/usr/bin/env python3
"""Toolchain integrity check: installed MSVC STL/CRT headers vs Microsoft's official VS channel package.

Why: on 2026-12-09 the installed MSVC 14.51.36231 header `__msvc_doom_core.hpp` was found replaced by a
2756-byte high-entropy blob (7.94 bits/byte) that no compiler can parse. Compiler binaries were verified
Authenticode-valid (Microsoft Corporation) and Defender reported no threat. This tool makes that check
repeatable and produces a *project-local* overlay for corrupted files -- it NEVER modifies the VS install.

Steps:
  1. resolve the official VS 18 channel -> vsman manifest (HTTPS, Microsoft CDN)
  2. pick Microsoft.VC.<maj>.<min>.CRT.Headers.base matching the installed toolset's major.minor
  3. download the .vsix, verify SHA-256 from the manifest, safe-extract to third_party/msvc_headers/<ver>/
  4. diff every installed header against the official one; classify: identical / differs-text / CORRUPT
     (non-text or entropy > 7.5 bits/byte) / missing-locally / extra-locally
  5. copy official versions of CORRUPT files only into build/toolchain_overlay/msvc_include/ (devenv
     prepends that dir to INCLUDE) and write security/TOOLCHAIN_INTEGRITY.json

Usage: .venv/Scripts/python.exe -I tools/security/toolchain_integrity.py [--channel URL]

Exit codes: 0 no corrupt header; 2 corrupt header(s) found (overlay written); 1 error: a one-line
message and no report (no Visual Studio found, a download failed, the channel or manifest lacks the
expected item, a SHA-256 mismatch, or a package member that would land outside
third_party/msvc_headers/<version>/).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import re
import shutil
import subprocess
import sys
import urllib.request
import zipfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
VSWHERE = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
OVERLAY = ROOT / "build" / "toolchain_overlay" / "msvc_include"
REPORT = ROOT / "security" / "TOOLCHAIN_INTEGRITY.json"
UA = {"User-Agent": "studious-palm-tree-toolchain-integrity/1.0"}
# A header is CORRUPT when it is not plausibly text: Shannon entropy above this many bits/byte (the
# 2026-12-09 blob measured 7.94), or more than this fraction of bytes below 0x20 other than
# TAB/LF/VT/FF/CR.
CORRUPT_ENTROPY_BITS = 7.5
MAX_CONTROL_FRACTION = 0.01
# Package members whose path contains this segment are headers; the path after its first occurrence
# is the header's include-relative name.
INCLUDE_MARKER = "/include/"


class IntegrityError(RuntimeError):
    """The check cannot run or its input is not trustworthy: reported as one line, exit code 1."""


def fetch(url: str) -> bytes:
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=600) as r:  # noqa: S310
        return r.read()


def entropy(data: bytes) -> float:
    if not data:
        return 0.0
    c = Counter(data)
    n = len(data)
    return -sum(v / n * math.log2(v / n) for v in c.values())


def looks_corrupt(data: bytes) -> bool:
    if not data:
        return False
    if entropy(data) > CORRUPT_ENTROPY_BITS:
        return True
    ctrl = sum(1 for b in data if b < 9 or (13 < b < 32))
    return ctrl / len(data) > MAX_CONTROL_FRACTION


def norm(data: bytes) -> bytes:
    return data.replace(b"\r\n", b"\n")


def installed_toolset() -> Path:
    try:
        out = subprocess.run([str(VSWHERE), "-latest", "-products", "*", "-property", "installationPath"],
                             capture_output=True, text=True).stdout
    except OSError as ex:
        raise IntegrityError(f"cannot run vswhere ({VSWHERE}): {ex}") from None
    lines = out.strip().splitlines()
    if not lines:
        raise IntegrityError("vswhere reported no Visual Studio installation")
    vs = Path(lines[0].strip())
    version_file = vs / "VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt"
    try:
        ver = version_file.read_text().strip()
    except OSError as ex:
        raise IntegrityError(f"cannot read the default MSVC toolset version: {ex}") from None
    if not ver:
        raise IntegrityError(f"{version_file} is empty")
    return vs / "VC" / "Tools" / "MSVC" / ver


def manifest_url(channel: dict) -> str:
    """URL of the vsman manifest named by the channel's "Manifest" item."""
    item = next((i for i in channel.get("channelItems", []) if i.get("type") == "Manifest"), None)
    try:
        return str(item["payloads"][0]["url"])  # type: ignore[index]
    except (TypeError, KeyError, IndexError):
        raise IntegrityError("the channel has no Manifest item with a payload URL") from None


def find_package(vsman: dict, pkg_id: str) -> dict:
    pkg = next((p for p in vsman.get("packages", []) if p.get("id") == pkg_id), None)
    if pkg is None:
        raise IntegrityError(f"package {pkg_id} is not in the channel manifest "
                             "(no official headers for the installed toolset's major.minor)")
    if not pkg.get("payloads"):
        raise IntegrityError(f"package {pkg_id} has no payload")
    # The version becomes a directory and a file name below third_party/: an ASCII string of digits and dots.
    version = pkg.get("version")
    if not isinstance(version, str) or not re.fullmatch(r"[0-9]+(\.[0-9]+)+", version):
        raise IntegrityError(f"package {pkg_id} has an unexpected version {version!r}; refusing")
    return pkg


def check_member(rel: str) -> str:
    """rel, unless it is absolute, has a drive or ':' (alternate data stream), a NUL, or an empty or
    '..' component (for example "x/include//abs.h" or "x/include/D:/evil.h" give "/abs.h", "D:/evil.h")."""
    if (not rel or rel.startswith("/") or ":" in rel or "\x00" in rel
            or any(p in ("", "..") for p in rel.split("/"))):
        raise IntegrityError(f"package member {rel!r} is not a plain relative path; refusing")
    return rel


def contained(base: Path, rel: str) -> Path:
    """base / rel after check_member, refusing a result outside base (the containment check of
    tools/fetch_deps.py safe_extract)."""
    check_member(rel)
    base = base.resolve()
    out = (base / rel).resolve()
    if out == base or not out.is_relative_to(base):
        raise IntegrityError(f"package member {rel!r} resolves outside {base.name}; refusing")
    return out


def official_headers(vsix: Path) -> dict[str, bytes]:
    """The package's include/ files by include-relative name. Every name is checked (check_member)
    before the caller writes anything."""
    official: dict[str, bytes] = {}
    with zipfile.ZipFile(vsix) as z:
        for info in z.infolist():
            name = info.filename.replace("\\", "/")
            if info.is_dir() or INCLUDE_MARKER not in name:
                continue
            rel = name.split(INCLUDE_MARKER, 1)[1]
            official[check_member(rel)] = z.read(info)
    return official


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--channel", default="https://aka.ms/vs/18/stable/channel")
    args = ap.parse_args(argv)
    try:
        return check(args.channel)
    except IntegrityError as ex:
        print(f"[integrity] ERROR: {ex}", file=sys.stderr)
        return 1
    except (OSError, ValueError, KeyError, zipfile.BadZipFile) as ex:  # network, files, JSON, archive
        print(f"[integrity] ERROR: {type(ex).__name__}: {ex}", file=sys.stderr)
        return 1


def check(channel_url: str) -> int:
    toolset = installed_toolset()
    inst_ver = toolset.name
    maj_min = ".".join(inst_ver.split(".")[:2])
    print(f"[integrity] installed toolset {inst_ver} at {toolset}")

    channel = json.loads(fetch(channel_url))
    vsman = json.loads(fetch(manifest_url(channel)))
    pkg_id = f"Microsoft.VC.{maj_min}.CRT.Headers.base"
    pkg = find_package(vsman, pkg_id)
    payload = pkg["payloads"][0]
    print(f"[integrity] official package {pkg_id} {pkg['version']} ({payload['size']} bytes)")

    dl = ROOT / "third_party" / "_downloads" / f"{pkg_id}.{pkg['version']}.vsix"
    dl.parent.mkdir(parents=True, exist_ok=True)
    if not dl.exists():
        dl.write_bytes(fetch(payload["url"]))
    sha = hashlib.sha256(dl.read_bytes()).hexdigest()
    if sha.lower() != payload["sha256"].lower():
        dl.unlink()
        raise IntegrityError(f"SHA-256 MISMATCH: manifest {payload['sha256']} vs {sha}")
    print("[integrity] SHA-256 verified against Microsoft channel manifest")

    official = official_headers(dl)
    if not official:
        raise IntegrityError("no include/ files found in package")
    off_dir = ROOT / "third_party" / "msvc_headers" / pkg["version"]
    for rel, data in official.items():
        out = contained(off_dir, rel)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(data)

    inc = toolset / "include"
    local = {p.relative_to(inc).as_posix(): p for p in inc.rglob("*") if p.is_file()}
    rows = {"identical": [], "differs_text": [], "CORRUPT": [], "missing_locally": [], "extra_locally": []}
    for rel, data in sorted(official.items()):
        lp = local.get(rel)
        if lp is None:
            rows["missing_locally"].append(rel)
            continue
        ld = lp.read_bytes()
        if norm(ld) == norm(data):
            rows["identical"].append(rel)
        elif looks_corrupt(ld):
            rows["CORRUPT"].append({"file": rel, "local_size": len(ld), "local_entropy": round(entropy(ld), 3),
                                    "local_sha256": hashlib.sha256(ld).hexdigest(),
                                    "official_size": len(data), "official_sha256": hashlib.sha256(data).hexdigest()})
        else:
            rows["differs_text"].append(rel)
    rows["extra_locally"] = sorted(set(local) - set(official))
    # local files with no official counterpart can also be corrupt
    extra_corrupt = [r for r in rows["extra_locally"] if looks_corrupt(local[r].read_bytes())]

    if OVERLAY.exists():
        shutil.rmtree(OVERLAY)
    for c in rows["CORRUPT"]:
        dst = contained(OVERLAY, c["file"])
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(official[c["file"]])

    report = {
        "installed_toolset": inst_ver, "installed_path": str(toolset),
        "official_package": {"id": pkg_id, "version": pkg["version"], "sha256": payload["sha256"],
                             "url": payload["url"], "channel": channel_url},
        "note": ("official package is the newest servicing build of the same major.minor; text differences "
                 "between patch builds are expected and are NOT treated as corruption"),
        "counts": {k: len(v) for k, v in rows.items()},
        "corrupt": rows["CORRUPT"], "extra_locally_corrupt": extra_corrupt,
        "differs_text": rows["differs_text"], "missing_locally": rows["missing_locally"],
        "overlay_dir": str(OVERLAY.relative_to(ROOT)) if rows["CORRUPT"] else None,
    }
    REPORT.write_text(json.dumps(report, indent=2) + "\n")
    print(f"[integrity] {report['counts']}")
    for c in rows["CORRUPT"]:
        print(f"[integrity] CORRUPT {c['file']} (local {c['local_size']} B, entropy {c['local_entropy']}) "
              f"-> overlay with official {c['official_size']} B")
    if extra_corrupt:
        print(f"[integrity] CORRUPT local-only files (no official counterpart): {extra_corrupt}")
    print(f"[integrity] report: {REPORT.relative_to(ROOT)}")
    return 2 if (rows["CORRUPT"] or extra_corrupt) else 0


if __name__ == "__main__":
    sys.exit(main())
