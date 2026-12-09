#!/usr/bin/env python3
"""Fetch + verify pinned official-vendor dependencies (zero-trust).

Pipeline per artifact:
  1. download from the official channel (api.nuget.org / GitHub release of a verified org / git tag)
  2. verify the registry-published digest (NuGet catalog SHA-512, GitHub asset sha256 digest)
  3. extract with path-traversal (zip-slip) protection into a fresh directory under third_party/
  4. Authenticode-verify every PE (.dll/.exe) inside and record the signer
  5. Windows Defender custom scan of the extracted tree
  6. write config/deps.lock.json (committed) so every later session knows exactly what is on disk

Run with an isolated interpreter:  .venv/Scripts/python.exe -I tools/fetch_deps.py [--only NAME]
Nothing downloaded is ever executed by this script.
"""
from __future__ import annotations

import argparse
import base64
import gzip
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "config" / "deps.manifest.json"
LOCK = ROOT / "config" / "deps.lock.json"
DL_CACHE = ROOT / "third_party" / "_downloads"
MPCMDRUN = Path(r"C:\Program Files\Windows Defender\MpCmdRun.exe")
UA = {"User-Agent": "vi-native-fetch-deps/1.0"}
FORCE = False  # set by --force: re-extract even when the marker digest matches


def redact(text: str) -> str:
    """Replace machine-specific absolute paths (repo root, user profile) so committed records are
    publishable and machine-independent."""
    for prefix, token in ((str(ROOT), "<repo>"), (ROOT.as_posix(), "<repo>"),
                          (str(Path.home()), "<home>"), (Path.home().as_posix(), "<home>")):
        text = re.sub(re.escape(prefix), token, text, flags=re.IGNORECASE)
    return text


def http_get(url: str) -> bytes:
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=300) as r:  # noqa: S310 (https only, fixed hosts)
        data = r.read()
        if r.headers.get("Content-Encoding", "").lower() == "gzip":
            data = gzip.decompress(data)
        return data


def http_json(url: str):
    return json.loads(http_get(url))


MARKER = ".vi_extracted.json"


def safe_extract(zip_path: Path, dest: Path, digest: str = "", force: bool = False) -> int:
    """Extract zip into a fresh dest. Idempotent: if dest carries a marker with the same verified
    archive digest, nothing is touched (never yank files from under a running build)."""
    dest = dest.resolve()
    marker = dest / MARKER
    if digest and not force and marker.exists():
        try:
            m = json.loads(marker.read_text())
            if m.get("digest") == digest:
                return int(m.get("files", 0))
        except (OSError, ValueError):
            pass
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    n = 0
    with zipfile.ZipFile(zip_path) as z:
        for info in z.infolist():
            name = info.filename.replace("\\", "/")
            if name.startswith("/") or ".." in Path(name).parts or ":" in name:
                raise RuntimeError(f"zip-slip attempt blocked: {info.filename!r} in {zip_path.name}")
            target = (dest / name).resolve()
            if not str(target).startswith(str(dest)):
                raise RuntimeError(f"zip-slip attempt blocked: {info.filename!r}")
            if info.is_dir():
                target.mkdir(parents=True, exist_ok=True)
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            with z.open(info) as src, open(target, "wb") as out:
                shutil.copyfileobj(src, out)
            n += 1
    if digest:
        marker.write_text(json.dumps({"digest": digest, "files": n, "archive": zip_path.name}))
    return n


def authenticode_report(root: Path) -> dict:
    """Return {signer: count} and a list of unsigned/invalid PE files."""
    ps = (
        "$ErrorActionPreference='SilentlyContinue';"
        f"Get-ChildItem -LiteralPath '{root}' -Recurse -File | Where-Object {{ $_.Extension -in '.dll','.exe','.sys' }} | ForEach-Object {{"
        " $s = Get-AuthenticodeSignature -LiteralPath $_.FullName;"
        " $subj = if ($s.SignerCertificate) { $s.SignerCertificate.Subject } else { '' };"
        " '{0}|{1}|{2}' -f $s.Status, $subj, $_.FullName }"
    )
    out = subprocess.run(["powershell.exe", "-NoProfile", "-Command", ps],
                         capture_output=True, text=True, timeout=1800).stdout
    signers: dict[str, int] = {}
    bad: list[str] = []
    for line in out.splitlines():
        parts = line.split("|", 2)
        if len(parts) != 3:
            continue
        status, subject, path = parts
        cn = next((p.strip()[3:] for p in subject.split(",") if p.strip().startswith("CN=")), "")
        o = next((p.strip()[2:] for p in subject.split(",") if p.strip().startswith("O=")), "")
        key = f"{status}: {o or cn or '<unsigned>'}"
        signers[key] = signers.get(key, 0) + 1
        if status != "Valid":
            bad.append(f"{status}: {os.path.relpath(path, ROOT)}")
    return {"pe_files": sum(signers.values()), "signers": signers, "not_valid": bad}


def defender_scan(path: Path) -> dict:
    if not MPCMDRUN.exists():
        return {"ran": False, "reason": "MpCmdRun.exe not found"}
    p = subprocess.run([str(MPCMDRUN), "-Scan", "-ScanType", "3", "-File", str(path), "-DisableRemediation"],
                       capture_output=True, text=True, timeout=1800)
    text = redact((p.stdout + p.stderr).strip())
    # MpCmdRun: 0 = no threats, 2 = threats found
    return {"ran": True, "exit_code": p.returncode, "clean": p.returncode == 0,
            "summary": " ".join(text.split())[-300:]}


def nuget_package(entry: dict) -> dict:
    pid, ver = entry["id"], entry["version"]
    lid = pid.lower()
    leaf = http_json(f"https://api.nuget.org/v3/registration5-gz-semver2/{lid}/{ver}.json")
    catalog = http_json(leaf["catalogEntry"])
    algo = catalog.get("packageHashAlgorithm", "SHA512").upper()
    expected = catalog["packageHash"]
    url = f"https://api.nuget.org/v3-flatcontainer/{lid}/{ver}/{lid}.{ver}.nupkg"
    DL_CACHE.mkdir(parents=True, exist_ok=True)
    nupkg = DL_CACHE / f"{lid}.{ver}.nupkg"
    if not nupkg.exists():
        nupkg.write_bytes(http_get(url))
    if algo != "SHA512":
        raise RuntimeError(f"unexpected hash algo {algo} for {pid}")
    actual = base64.b64encode(hashlib.sha512(nupkg.read_bytes()).digest()).decode()
    if actual != expected:
        nupkg.unlink()
        raise RuntimeError(f"HASH MISMATCH for {pid} {ver}: expected {expected} got {actual}")
    dest = ROOT / entry["dest"]
    nfiles = safe_extract(nupkg, dest, digest=actual, force=FORCE)
    return {"kind": "nuget", "id": pid, "version": ver, "url": url,
            "sha512_b64": actual, "hash_verified_against": "nuget catalog packageHash",
            "files": nfiles, "dest": entry["dest"], "published": catalog.get("published", ""),
            "authors": catalog.get("authors", ""), "purpose": entry.get("purpose", "")}


def github_release(entry: dict) -> dict:
    repo, tag, asset_name = entry["repo"], entry["tag"], entry["asset"]
    rel = json.loads(subprocess.run(["gh", "api", f"repos/{repo}/releases/tags/{tag}"],
                                    capture_output=True, text=True, check=True).stdout)
    asset = next(a for a in rel["assets"] if a["name"] == asset_name)
    digest = asset.get("digest") or ""
    DL_CACHE.mkdir(parents=True, exist_ok=True)
    zpath = DL_CACHE / asset_name
    if not zpath.exists():
        zpath.write_bytes(http_get(asset["browser_download_url"]))
    sha256 = hashlib.sha256(zpath.read_bytes()).hexdigest()
    verified = "none-published"
    if digest.startswith("sha256:"):
        if digest.split(":", 1)[1].lower() != sha256:
            zpath.unlink()
            raise RuntimeError(f"HASH MISMATCH for {asset_name}: {digest} vs sha256:{sha256}")
        verified = "github release asset digest"
    dest = ROOT / entry["dest"]
    nfiles = safe_extract(zpath, dest, digest=sha256, force=FORCE)
    return {"kind": "github_release", "repo": repo, "tag": tag, "asset": asset_name,
            "url": asset["browser_download_url"], "sha256": sha256, "hash_verified_against": verified,
            "uploader": (asset.get("uploader") or {}).get("login", ""), "published": rel.get("published_at", ""),
            "files": nfiles, "dest": entry["dest"], "purpose": entry.get("purpose", "")}


def git_dep(entry: dict) -> dict:
    dest = ROOT / entry["dest"]
    if not dest.exists():
        cmd = ["git", "-c", "core.hooksPath=NUL", "clone", "--depth", "1", "--branch", entry["ref"]]
        if entry.get("submodules"):
            cmd += ["--recurse-submodules", "--shallow-submodules"]
        subprocess.run(cmd + [entry["url"], str(dest)], check=True)
    sha = subprocess.run(["git", "-C", str(dest), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    subs = subprocess.run(["git", "-C", str(dest), "submodule", "status", "--recursive"],
                          capture_output=True, text=True).stdout.strip().splitlines()
    return {"kind": "git", "url": entry["url"], "ref": entry["ref"], "commit": sha,
            "submodules": [s.strip() for s in subs], "dest": entry["dest"], "purpose": entry.get("purpose", "")}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", help="substring filter on id/repo/url")
    ap.add_argument("--skip", action="append", default=[], help="substring filter to exclude (repeatable)")
    ap.add_argument("--no-scan", action="store_true", help="skip Defender scan (NOT recommended)")
    ap.add_argument("--force", action="store_true", help="re-extract even if already extracted with the same digest")
    args = ap.parse_args()
    global FORCE
    FORCE = args.force
    manifest = json.loads(MANIFEST.read_text())
    lock = json.loads(LOCK.read_text()) if LOCK.exists() else {"artifacts": {}}
    jobs = [("nuget", e, e["id"]) for e in manifest.get("nuget", [])]
    jobs += [("github_release", e, f'{e["repo"]}@{e["tag"]}') for e in manifest.get("github_release", [])]
    jobs += [("git", e, e["url"]) for e in manifest.get("git", [])]
    failures = 0
    for kind, entry, key in jobs:
        if args.only and args.only.lower() not in key.lower():
            continue
        if any(sk.lower() in key.lower() for sk in args.skip):
            continue
        print(f"[fetch] {key} ...", flush=True)
        try:
            rec = {"nuget": nuget_package, "github_release": github_release, "git": git_dep}[kind](entry)
            dest = ROOT / entry["dest"]
            rec["authenticode"] = authenticode_report(dest)
            rec["defender"] = {"ran": False, "reason": "--no-scan"} if args.no_scan else defender_scan(dest)
            lock["artifacts"][key] = rec
            sig = rec["authenticode"]
            print(f"   ok  files={rec.get('files', '-')}  hash={rec.get('hash_verified_against', rec.get('commit', ''))}"
                  f"  signers={sig['signers']}  defender_clean={rec['defender'].get('clean')}", flush=True)
            if sig["not_valid"]:
                print(f"   WARN non-valid signatures: {sig['not_valid'][:5]}", flush=True)
        except Exception as ex:  # noqa: BLE001
            failures += 1
            print(f"   FAIL {key}: {ex}", flush=True)
    LOCK.write_text(json.dumps(lock, indent=2, sort_keys=True) + "\n")
    print(f"[fetch] wrote {LOCK.relative_to(ROOT)}; failures={failures}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
