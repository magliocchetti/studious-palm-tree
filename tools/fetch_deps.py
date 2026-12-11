#!/usr/bin/env python3
"""Fetch + verify pinned official-vendor dependencies (zero-trust).

Pipeline per artifact:
  1. download from the official channel (api.nuget.org / GitHub release of a verified org / git tag /
     gpuopen.com for AMD's machine-readable ISA)
  2. verify the registry-published digest (NuGet catalog SHA-512, GitHub asset sha256 digest). Where the
     vendor publishes no digest (gpuopen), the first fetch pins a trust-on-first-use sha256 in the lock
     and every later fetch must reproduce it or fail (documented exception: security/DEPENDENCY_AUDIT.md)
  3. extract with path-traversal (zip-slip) protection into a fresh directory under third_party/
  4. Authenticode-verify every PE (.dll/.exe/.sys) inside and record the signer
  5. Windows Defender custom scan of the extracted tree (gpuopen: also of the archive, before extracting)
  6. write config/deps.lock.json (committed) so every later session knows exactly what is on disk

Run with an isolated interpreter:  .venv/Scripts/python.exe -I tools/fetch_deps.py [--only NAME]
Nothing downloaded is ever executed by this script.
"""
from __future__ import annotations

import argparse
import base64
import datetime as _dt
import gzip
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path, PurePosixPath
from typing import Any, Callable, Iterable

ROOT = Path(__file__).resolve().parents[1]
MANIFEST = ROOT / "config" / "deps.manifest.json"
LOCK = ROOT / "config" / "deps.lock.json"
DL_CACHE = ROOT / "third_party" / "_downloads"
MPCMDRUN = Path(r"C:\Program Files\Windows Defender\MpCmdRun.exe")
UA = {"User-Agent": "studious-palm-tree-fetch-deps/1.0"}
FORCE = False  # set by --force: re-extract even when the marker digest matches


class FetchError(RuntimeError):
    """A verification gate failed: the artifact is rejected and nothing is recorded for it."""


def utc_now() -> str:
    return _dt.datetime.now(_dt.timezone.utc).replace(microsecond=0).isoformat().replace("+00:00", "Z")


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


def http_json(url: str) -> Any:
    return json.loads(http_get(url))


MARKER = ".vi_extracted.json"
_WIN_RESERVED = frozenset({"CON", "PRN", "AUX", "NUL", *(f"COM{i}" for i in range(1, 10)),
                           *(f"LPT{i}" for i in range(1, 10))})


def check_member_name(raw: str) -> str:
    """Return the '/'-normalized member name, or raise FetchError for anything that could land outside
    the destination or alias a device: absolute paths, UNC paths, drive letters (also drive-relative
    'C:x'), '..' components, NUL bytes, Windows device names and components ending in '.' or ' '
    (Win32 strips those, so two different names could collide)."""
    name = raw.replace("\\", "/")
    if not name or name.startswith("/") or ":" in name or "\x00" in name:
        raise FetchError(f"zip-slip attempt blocked: {raw!r}")
    parts = [p for p in name.split("/") if p not in ("", ".")]
    for p in parts:
        if p == ".." or p[-1] in ". " or p.split(".", 1)[0].upper() in _WIN_RESERVED:
            raise FetchError(f"zip-slip attempt blocked: {raw!r}")
    return name


def _validated_members(z: zipfile.ZipFile, zip_path: Path, max_bytes: int | None) -> list[zipfile.ZipInfo]:
    """Every member of the open archive, after checking all member names and, when max_bytes is
    given, the declared total uncompressed size (decompression-bomb guard). Nothing is decompressed."""
    infos = z.infolist()
    for info in infos:
        check_member_name(info.filename)
    total = sum(i.file_size for i in infos)
    if max_bytes is not None and total > max_bytes:
        raise FetchError(f"{zip_path.name}: {total} uncompressed bytes exceed the {max_bytes}-byte limit")
    return infos


def safe_extract(zip_path: Path, dest: Path, digest: str = "", force: bool = False,
                 max_bytes: int | None = None) -> int:
    """Extract zip into a fresh dest. Idempotent: if dest carries a marker with the same verified
    archive digest, nothing is touched (never yank files from under a running build).
    Every member name is validated BEFORE dest is touched, so a hostile archive leaves nothing behind.
    max_bytes bounds the total uncompressed size (decompression-bomb guard)."""
    dest = dest.resolve()
    marker = dest / MARKER
    if digest and not force and marker.exists():
        try:
            m = json.loads(marker.read_text())
            if m.get("digest") == digest:
                return int(m.get("files", 0))
        except (OSError, ValueError):
            pass
    with zipfile.ZipFile(zip_path) as z:
        _validated_members(z, zip_path, max_bytes)
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    n = 0
    with zipfile.ZipFile(zip_path) as z:
        for info in z.infolist():
            name = check_member_name(info.filename)
            target = (dest / name).resolve()
            if info.is_dir() and target == dest:
                continue  # a "./" entry
            if target == dest or not target.is_relative_to(dest):
                raise FetchError(f"zip-slip attempt blocked: {info.filename!r}")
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


def zip_members(zip_path: Path, max_bytes: int | None = None) -> list[dict[str, Any]]:
    """Name, size and sha256 of every file member (validated names only), for the lock record.
    Names and the declared total size are checked BEFORE any member is decompressed (zipfile never
    yields more than a member's declared file_size), so a decompression bomb is refused up front."""
    out: list[dict[str, Any]] = []
    with zipfile.ZipFile(zip_path) as z:
        for info in _validated_members(z, zip_path, max_bytes):
            name = check_member_name(info.filename)
            if info.is_dir():
                continue
            h = hashlib.sha256()
            with z.open(info) as f:
                for chunk in iter(lambda: f.read(1 << 20), b""):
                    h.update(chunk)
            out.append({"name": name, "size": info.file_size, "sha256": h.hexdigest()})
    return out


AUTHENTICODE_ROOT_ENV = "VI_AUTHENTICODE_ROOT"
# The root reaches PowerShell through the environment, never through the script text, so no character
# in a path (an apostrophe, a `$`) can change how the script parses. 'Stop' turns any error (an
# unreadable directory, a file Get-AuthenticodeSignature cannot open) into a non-zero exit. -Force
# includes hidden and system files. One output line per PE file: "<status>|<signer subject>|<path>".
_AUTHENTICODE_PS = (
    "$ErrorActionPreference='Stop';"
    f"Get-ChildItem -LiteralPath $env:{AUTHENTICODE_ROOT_ENV} -Recurse -File -Force"
    " | Where-Object { $_.Extension -in '.dll','.exe','.sys' } | ForEach-Object {"
    " $s = Get-AuthenticodeSignature -LiteralPath $_.FullName;"
    " $subj = if ($s.SignerCertificate) { $s.SignerCertificate.Subject } else { '' };"
    " '{0}|{1}|{2}' -f $s.Status, $subj, $_.FullName }"
)


def authenticode_report(root: Path) -> dict:
    """Authenticode status of every .dll/.exe/.sys under root: the PE count, a count per
    "<status>: <signer>" and the repo-relative paths whose signature is not Valid.

    Fails closed (FetchError) when PowerShell cannot be started, exits non-zero, or prints a line that
    is not "<status>|<subject>|<path>" with a status and a path: a check that did not run must never
    read as "no PE files"."""
    where = redact(str(root))
    env = dict(os.environ)
    env[AUTHENTICODE_ROOT_ENV] = str(root)
    # Windows PowerShell 5.1 rebuilds its default module path when PSModulePath is unset. An inherited
    # PowerShell 7 PSModulePath makes it fail to load Microsoft.PowerShell.Security, so that
    # Get-AuthenticodeSignature returns nothing for every file. Environment names are case-insensitive on
    # Windows and os.environ stores them upper-cased ("PSMODULEPATH"), so match the name in any case.
    for name in [k for k in env if k.upper() == "PSMODULEPATH"]:
        del env[name]
    try:
        proc = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", _AUTHENTICODE_PS],
                              capture_output=True, text=True, timeout=1800, env=env)
    except (OSError, subprocess.TimeoutExpired) as ex:
        raise FetchError(f"Authenticode check of {where} could not run: {ex}") from None
    if proc.returncode != 0:
        detail = " ".join(redact(proc.stderr or proc.stdout or "").split())[:300]
        raise FetchError(f"Authenticode check of {where} failed (PowerShell exit code {proc.returncode}): {detail}")
    signers: dict[str, int] = {}
    bad: list[str] = []
    for line in proc.stdout.splitlines():
        if not line.strip():
            continue
        parts = line.split("|")
        if len(parts) < 3 or not parts[0].strip() or not parts[-1].strip():
            raise FetchError(f"Authenticode check of {where}: unparseable PowerShell output line {redact(line)!r}")
        # A Windows path cannot contain '|', so the path is the last field; the subject may contain one.
        status, subject, path = parts[0].strip(), "|".join(parts[1:-1]), parts[-1].strip()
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
    # Exit 0 = no malware found; 2 = malware found or scan errors, so anything but 0 is not clean.
    # Source: Microsoft Learn, "Configure and manage Microsoft Defender Antivirus with the MpCmdRun
    # command-line tool" (-ScanType return codes).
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
        raise FetchError(f"unexpected hash algo {algo} for {pid}")
    actual = base64.b64encode(hashlib.sha512(nupkg.read_bytes()).digest()).decode()
    if actual != expected:
        nupkg.unlink()
        raise FetchError(f"HASH MISMATCH for {pid} {ver}: expected {expected} got {actual}")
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
    asset = next((a for a in rel.get("assets", []) if a.get("name") == asset_name), None)
    if asset is None:
        raise FetchError(f"release {repo}@{tag} has no asset named {asset_name!r} "
                         f"(assets: {sorted(str(a.get('name')) for a in rel.get('assets', []))})")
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
            raise FetchError(f"HASH MISMATCH for {asset_name}: {digest} vs sha256:{sha256}")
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


# =============================================================================================
# gpuopen: AMD GPUOpen downloads. AMD publishes no digest, so the pin is trust-on-first-use (TOFU):
# the first verified fetch records sha256 in the lock and every later fetch must reproduce it.
# =============================================================================================
GPUOPEN_MAX_UNCOMPRESSED = 512 * 1024 * 1024  # decompression-bomb guard for the extracted tree


def check_allowed_url(url: str, allowed_hosts: Iterable[str]) -> None:
    """Raise FetchError unless url is https on exactly one of allowed_hosts (no userinfo, port 443)."""
    hosts = {h.lower() for h in allowed_hosts}
    try:
        p = urllib.parse.urlsplit(url)
        port = p.port
    except ValueError as ex:
        raise FetchError(f"refusing malformed URL {url!r}: {ex}") from None
    host = (p.hostname or "").lower()
    if p.scheme != "https":
        raise FetchError(f"refusing non-https URL {url!r}")
    if p.username is not None or p.password is not None:
        raise FetchError(f"refusing URL with credentials {url!r}")
    if host not in hosts:
        raise FetchError(f"refusing URL outside the allowed hosts {sorted(hosts)}: {url!r}")
    if port not in (None, 443):
        raise FetchError(f"refusing URL with a non-standard port {url!r}")


class AllowedHostRedirectHandler(urllib.request.HTTPRedirectHandler):
    """Follows a redirect only to https on an allowed host (exact match, no subdomains); records the chain."""
    max_redirections = 5

    def __init__(self, allowed_hosts: Iterable[str]) -> None:
        self.allowed_hosts = frozenset(h.lower() for h in allowed_hosts)
        self.chain: list[str] = []

    def redirect_request(self, req, fp, code, msg, headers, newurl):  # noqa: ANN001 (stdlib signature)
        try:
            check_allowed_url(newurl, self.allowed_hosts)
        except FetchError as ex:
            fp.close()
            raise FetchError(f"redirect {code} from {req.full_url} rejected: {ex}") from None
        self.chain.append(f"{code} {newurl}")
        return super().redirect_request(req, fp, code, msg, headers, newurl)


def make_opener(*handlers: urllib.request.BaseHandler) -> urllib.request.OpenerDirector:
    """Opener factory (tests replace it with one whose HTTPS handler serves canned responses)."""
    return urllib.request.build_opener(*handlers)


def served_names(final_url: str, headers: Any) -> list[str]:
    """File name(s) the server presents: the final URL's last path segment, plus the
    Content-Disposition filename when the server sends one."""
    names = [PurePosixPath(urllib.parse.unquote(urllib.parse.urlsplit(final_url).path)).name]
    cd_name = headers.get_filename() if hasattr(headers, "get_filename") else None
    if cd_name:
        names.append(cd_name)
    return names


def gpuopen_download(url: str, allowed_hosts: Iterable[str], expect_name: str,
                     expect_length: int) -> tuple[bytes, dict[str, Any]]:
    """GET url, following redirects only within allowed_hosts. Fails closed, before reading the body,
    if the served file name or Content-Length differ from the manifest; the error says what the
    server serves now so the owner can decide."""
    check_allowed_url(url, allowed_hosts)
    redirects = AllowedHostRedirectHandler(allowed_hosts)
    opener = make_opener(redirects)
    req = urllib.request.Request(url, headers={**UA, "Accept-Encoding": "identity"})
    with opener.open(req, timeout=300) as r:  # noqa: S310 (https only, allowed hosts only)
        final_url = r.geturl()
        check_allowed_url(final_url, allowed_hosts)
        names = served_names(final_url, r.headers)
        clen = (r.headers.get("Content-Length") or "").strip()
        if any(n != expect_name for n in names) or clen != str(expect_length):
            raise FetchError(
                f"server now serves name={names} Content-Length={clen or '<none>'} (final URL {final_url}); "
                f"the manifest expects {expect_name} / {expect_length} bytes. Refusing (fail closed): the owner "
                "must review the new file before config/deps.manifest.json is changed")
        encoding = (r.headers.get("Content-Encoding") or "identity").strip().lower()
        if encoding != "identity":
            raise FetchError(f"unexpected Content-Encoding {encoding!r}; refusing")
        data = r.read(expect_length + 1)
        meta = {"final_url": final_url, "redirects": list(redirects.chain), "http_status": r.getcode(),
                "content_type": r.headers.get("Content-Type", ""), "last_modified": r.headers.get("Last-Modified", ""),
                "etag": r.headers.get("ETag", "")}
    if len(data) != expect_length:
        raise FetchError(f"received {len(data)}{'+' if len(data) > expect_length else ''} bytes, "
                         f"Content-Length said {expect_length}; refusing")
    return data, meta


def _sha256_file(p: Path) -> str:
    with open(p, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def gpuopen_fetch(entry: dict, prior: dict | None = None, *, root: Path | None = None,
                  scan: Callable[[Path], dict] | None = defender_scan, force: bool = False) -> dict:
    """Download (or reuse the cached archive if it still matches the pin), enforce the TOFU pin,
    Defender-scan the archive, then extract it with safe_extract. `prior` is this artifact's current
    lock record; `scan=None` means --no-scan (recorded as not run), which is refused for the first,
    pinning fetch and allowed only to re-verify bytes that already match an existing pin."""
    root = ROOT if root is None else root
    name, length = entry["expect_name"], int(entry["expect_length"])
    hosts = entry["allowed_hosts"]
    pin = None
    if prior is not None:
        if not (prior.get("tofu") is True and re.fullmatch(r"[0-9a-f]{64}", str(prior.get("sha256", "")))):
            raise FetchError(f"the lock record for {name} carries no valid TOFU pin; refusing to re-pin silently")
        pin = prior["sha256"]
    if pin is None and scan is None:
        # OA-3 approved the TOFU pin together with a Defender scan: never create a pin unscanned.
        raise FetchError(f"{name}: the first (pinning) fetch requires the Defender scan; refusing --no-scan")
    cache = root / "third_party" / "_downloads" / name
    meta: dict[str, Any]
    if pin and not force and cache.is_file() and _sha256_file(cache) == pin:
        data = cache.read_bytes()
        meta = {k: prior.get(k) for k in ("final_url", "redirects", "http_status", "content_type",  # type: ignore[union-attr]
                                          "last_modified", "etag")}
        source = "cache (sha256 equals the TOFU pin)"
    else:
        data, meta = gpuopen_download(entry["url"], hosts, name, length)
        source = "network"
    sha256 = hashlib.sha256(data).hexdigest()
    if pin and sha256 != pin:
        raise FetchError(
            f"TOFU PIN MISMATCH for {name}: pinned sha256 {pin} (first fetched {prior.get('pinned_at')}), "  # type: ignore[union-attr]
            f"got {sha256}. Refusing. If AMD re-published the file, the owner reviews it and deletes this lock entry to re-pin.")
    cache.parent.mkdir(parents=True, exist_ok=True)
    if not (cache.is_file() and _sha256_file(cache) == sha256):
        tmp = cache.with_name(cache.name + f".tmp{os.getpid()}")
        tmp.write_bytes(data)
        os.replace(tmp, cache)
    if scan is None:
        archive_scan: dict[str, Any] = {"ran": False, "reason": "--no-scan"}
    else:
        archive_scan = scan(cache)
        if not (archive_scan.get("ran") and archive_scan.get("clean")):
            if archive_scan.get("ran"):
                cache.unlink(missing_ok=True)  # never leave a flagged archive behind
            raise FetchError(f"Defender scan of {name} did not come back clean: {archive_scan}")
    # Validates every member name and the declared total size before anything is decompressed.
    members = zip_members(cache, max_bytes=GPUOPEN_MAX_UNCOMPRESSED)
    dest = root / entry["dest"]
    nfiles = safe_extract(cache, dest, digest=sha256, force=force, max_bytes=GPUOPEN_MAX_UNCOMPRESSED)
    now = utc_now()
    return {"kind": "gpuopen", "name": name, "url": entry["url"], **meta, "content_length": length,
            "sha256": sha256, "tofu": True, "pinned_at": (prior or {}).get("pinned_at") or now,
            "last_verified": now, "fetched_from": source,
            "hash_verified_against": ("trust-on-first-use pin (first fetch; AMD publishes no digest)" if pin is None
                                      else "trust-on-first-use pin recorded in this lock"),
            "defender_archive": archive_scan, "members": members, "files": nfiles, "dest": entry["dest"],
            "purpose": entry.get("purpose", "")}


# =============================================================================================
# Manifest schema
# =============================================================================================
MANIFEST_KINDS: dict[str, tuple[str, ...]] = {
    "nuget": ("id", "version", "dest"),
    "github_release": ("repo", "tag", "asset", "dest"),
    "git": ("url", "ref", "dest"),
    "gpuopen": ("name", "url", "allowed_hosts", "expect_name", "expect_length", "dest", "tofu"),
}
_HOST_RE = re.compile(r"^[a-z0-9]([a-z0-9-]*[a-z0-9])?(\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)+$")
_ZIP_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*\.zip$")


def _valid_dest(dest: Any) -> bool:
    if not isinstance(dest, str) or "\\" in dest or ":" in dest or dest.startswith("/"):
        return False
    parts = PurePosixPath(dest).parts
    return (len(parts) >= 2 and parts[0] == "third_party" and ".." not in parts
            and parts[1] not in ("_quarantine", "_downloads"))


def lock_key(kind: str, entry: dict) -> str:
    return {"nuget": lambda e: e["id"], "github_release": lambda e: f'{e["repo"]}@{e["tag"]}',
            "git": lambda e: e["url"], "gpuopen": lambda e: f'gpuopen/{e["expect_name"]}'}[kind](entry)


def validate_manifest(manifest: Any) -> list[str]:
    """Schema check of config/deps.manifest.json; returns a list of errors (empty = valid)."""
    if not isinstance(manifest, dict):
        return ["manifest must be a JSON object"]
    errors: list[str] = []
    for kind, entries in manifest.items():
        if kind.startswith("_"):
            continue
        if kind not in MANIFEST_KINDS:
            errors.append(f"unknown dependency kind {kind!r} (known: {sorted(MANIFEST_KINDS)})")
            continue
        if not isinstance(entries, list):
            errors.append(f"{kind}: must be a list")
            continue
        for i, e in enumerate(entries):
            where = f"{kind}[{i}]"
            if not isinstance(e, dict):
                errors.append(f"{where}: must be an object")
                continue
            missing = [f for f in MANIFEST_KINDS[kind] if f not in e]
            if missing:
                errors.append(f"{where}: missing {missing}")
                continue
            if not _valid_dest(e["dest"]):
                errors.append(f"{where}: dest must be a relative path under third_party/ (not _quarantine/_downloads)")
            if kind == "gpuopen":
                hosts = e["allowed_hosts"]
                if (not isinstance(hosts, list) or not hosts
                        or not all(isinstance(h, str) and _HOST_RE.match(h) for h in hosts)):
                    errors.append(f"{where}: allowed_hosts must be a non-empty list of lower-case host names")
                else:
                    try:
                        check_allowed_url(e["url"], hosts)
                    except FetchError as ex:
                        errors.append(f"{where}: url: {ex}")
                if not (isinstance(e["expect_name"], str) and _ZIP_NAME_RE.match(e["expect_name"])):
                    errors.append(f"{where}: expect_name must be a plain .zip file name")
                if isinstance(e["expect_length"], bool) or not isinstance(e["expect_length"], int) \
                        or e["expect_length"] <= 0:
                    errors.append(f"{where}: expect_length must be a positive integer")
                if e["tofu"] is not True:
                    errors.append(f"{where}: tofu must be true (gpuopen publishes no digest to verify against)")
    return errors


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", help="substring filter on id/repo/url")
    ap.add_argument("--skip", action="append", default=[], help="substring filter to exclude (repeatable)")
    ap.add_argument("--no-scan", action="store_true", help="skip Defender scan (NOT recommended)")
    ap.add_argument("--force", action="store_true", help="re-extract even if already extracted with the same digest")
    args = ap.parse_args(argv)
    global FORCE
    FORCE = args.force
    manifest = json.loads(MANIFEST.read_text())
    errors = validate_manifest(manifest)
    if errors:
        for e in errors:
            print(f"[fetch] manifest error: {e}", flush=True)
        return 2
    lock = json.loads(LOCK.read_text()) if LOCK.exists() else {"artifacts": {}}
    jobs = [(kind, e, lock_key(kind, e)) for kind in MANIFEST_KINDS for e in manifest.get(kind, [])]
    failures = 0
    for kind, entry, key in jobs:
        if args.only and args.only.lower() not in key.lower():
            continue
        if any(sk.lower() in key.lower() for sk in args.skip):
            continue
        print(f"[fetch] {key} ...", flush=True)
        try:
            if kind == "gpuopen":
                rec = gpuopen_fetch(entry, lock["artifacts"].get(key), root=ROOT,
                                    scan=None if args.no_scan else defender_scan, force=FORCE)
            else:
                rec = {"nuget": nuget_package, "github_release": github_release, "git": git_dep}[kind](entry)
            dest = ROOT / entry["dest"]
            rec["authenticode"] = authenticode_report(dest)
            rec["defender"] = {"ran": False, "reason": "--no-scan"} if args.no_scan else defender_scan(dest)
            if rec["defender"].get("ran") and not rec["defender"].get("clean"):
                # A Defender hit rejects the artifact: nothing (in particular no TOFU pin) is recorded.
                raise FetchError(f"Defender scan of {entry['dest']} did not come back clean: {rec['defender']}")
            lock["artifacts"][key] = rec
            sig = rec["authenticode"]
            print(f"   ok  files={rec.get('files', '-')}  hash={rec.get('hash_verified_against', rec.get('commit', ''))}"
                  f"  signers={sig['signers']}  defender_clean={rec['defender'].get('clean')}", flush=True)
            if sig["not_valid"]:
                print(f"   WARN non-valid signatures: {sig['not_valid'][:5]}", flush=True)
        except Exception as ex:  # noqa: BLE001
            failures += 1
            print(f"   FAIL {key}: {ex}", flush=True)
    LOCK.write_text(json.dumps(lock, indent=2, sort_keys=True) + "\n", newline="\n")  # repo stores LF
    print(f"[fetch] wrote {LOCK.relative_to(ROOT)}; failures={failures}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
