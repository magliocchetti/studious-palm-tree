"""Offline tests for the 'gpuopen' kind of tools/fetch_deps.py (trust-on-first-use AMD ISA XML fetch).

No network: the opener factory is monkeypatched to an HTTPS handler that serves canned responses,
and every socket connect is made to fail loudly. The real urllib redirect machinery still runs, so
the redirect checks are exercised exactly as in production.
"""
from __future__ import annotations

import hashlib
import http.client
import importlib.util
import io
import json
import socket
import urllib.error
import urllib.request
import urllib.response
import zipfile
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("vi_fetch_deps_under_test", REPO / "tools" / "fetch_deps.py")
assert _spec is not None and _spec.loader is not None
fd = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(fd)

START = "https://gpuopen.com/download/machine-readable-isa/latest/"
NAME = "AMD_GPU_MR_ISA_XML_2026_08_06.zip"
FINAL = f"https://gpuopen.com/download/{NAME}"
KEY = f"gpuopen/{NAME}"


def make_zip(members: dict[str, bytes]) -> bytes:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_STORED) as z:
        for name, data in members.items():
            z.writestr(zipfile.ZipInfo(name), data)
    return buf.getvalue()


GOOD = make_zip({"LICENSE.txt": b"licence text\n", "amdgpu_isa_rdna2.xml": b"<Spec>" + b"A" * 64 + b"</Spec>"})
# Same length as GOOD, different bytes: what a silently re-published (or tampered) file looks like.
OTHER = make_zip({"LICENSE.txt": b"licence text\n", "amdgpu_isa_rdna2.xml": b"<Spec>" + b"B" * 64 + b"</Spec>"})
assert len(GOOD) == len(OTHER) and GOOD != OTHER


def entry(length: int = len(GOOD), **over) -> dict:
    e = {"name": "amd_isa_xml", "url": START, "allowed_hosts": ["gpuopen.com"], "expect_name": NAME,
         "expect_length": length, "tofu": True, "dest": "third_party/amd_isa_xml", "purpose": "test"}
    e.update(over)
    return e


class FakeHTTPS(urllib.request.HTTPSHandler):
    """Serves canned (status, headers, body) per URL. Subclassing HTTPSHandler makes build_opener drop
    the real one, so an unknown URL can never reach the network."""
    handler_order = 100

    def __init__(self, routes: dict[str, tuple[int, dict[str, str], bytes]]) -> None:
        super().__init__()
        self.routes = routes
        self.requested: list[str] = []
        self.served_url_override: dict[str, str] = {}

    def https_open(self, req: urllib.request.Request):
        url = req.full_url
        self.requested.append(url)
        if url not in self.routes:
            raise urllib.error.URLError(f"fake: no route for {url}")
        code, headers, body = self.routes[url]
        msg = http.client.HTTPMessage()
        for k, v in headers.items():
            msg[k] = v
        resp = urllib.response.addinfourl(io.BytesIO(body), msg, self.served_url_override.get(url, url), code)
        resp.msg = http.client.responses.get(code, "")  # HTTPErrorProcessor reads .msg
        return resp


class NoHTTP(urllib.request.HTTPHandler):
    def http_open(self, req: urllib.request.Request):
        raise AssertionError(f"plain-http request attempted: {req.full_url}")


def redirect_to(location: str) -> tuple[int, dict[str, str], bytes]:
    return (302, {"Location": location, "Content-Length": "0"}, b"")


def serve(body: bytes, length: str | None = None, extra: dict[str, str] | None = None) -> tuple:
    h = {"Content-Type": "application/zip", "Content-Length": str(len(body)) if length is None else length}
    if extra:
        h.update(extra)
    return (200, h, body)


@pytest.fixture(autouse=True)
def no_network(monkeypatch: pytest.MonkeyPatch) -> None:
    def boom(*_a, **_k):
        raise AssertionError("network access attempted in an offline test")

    monkeypatch.setattr(socket, "create_connection", boom)
    monkeypatch.setattr(socket.socket, "connect", boom)


@pytest.fixture
def fake(monkeypatch: pytest.MonkeyPatch) -> FakeHTTPS:
    f = FakeHTTPS({START: redirect_to(f"/download/{NAME}"), FINAL: serve(GOOD)})
    monkeypatch.setattr(fd, "make_opener", lambda *h: urllib.request.build_opener(f, NoHTTP(), *h))
    return f


def clean_scan(calls: list | None = None):
    def scan(p: Path) -> dict:
        if calls is not None:
            calls.append(p)
        return {"ran": True, "exit_code": 0, "clean": True, "summary": "fake scan: no threats"}
    return scan


# ---------------------------------------------------------------------------------------------
# Manifest schema
# ---------------------------------------------------------------------------------------------
def test_real_manifest_declares_gpuopen_and_validates() -> None:
    manifest = json.loads((REPO / "config" / "deps.manifest.json").read_text(encoding="utf-8"))
    assert fd.validate_manifest(manifest) == []
    (e,) = manifest["gpuopen"]
    assert e["url"] == START and e["expect_name"] == NAME and e["expect_length"] == 2294639
    assert e["allowed_hosts"] == ["gpuopen.com"] and e["tofu"] is True and e["dest"] == "third_party/amd_isa_xml"


def test_schema_accepts_minimal_gpuopen_entry() -> None:
    assert fd.validate_manifest({"_comment": "x", "gpuopen": [entry()]}) == []


@pytest.mark.parametrize("mutation, needle", [
    ({"url": "http://gpuopen.com/download/machine-readable-isa/latest/"}, "non-https"),
    ({"url": "https://gpuopen.com.evil.example/x/"}, "outside the allowed hosts"),
    ({"allowed_hosts": []}, "allowed_hosts"),
    ({"allowed_hosts": ["*.gpuopen.com"]}, "allowed_hosts"),
    ({"expect_name": "../AMD.zip"}, "expect_name"),
    ({"expect_length": True}, "expect_length"),
    ({"expect_length": 0}, "expect_length"),
    ({"tofu": False}, "tofu must be true"),
    ({"dest": "third_party/_quarantine/amd"}, "dest"),
    ({"dest": "../outside"}, "dest"),
])
def test_schema_rejects_bad_gpuopen_entries(mutation: dict, needle: str) -> None:
    errors = fd.validate_manifest({"gpuopen": [entry(**mutation)]})
    assert any(needle in e for e in errors), errors


def test_schema_rejects_unknown_kind_and_missing_fields() -> None:
    errors = fd.validate_manifest({"ftp": [], "gpuopen": [{"url": START}]})
    assert any("unknown dependency kind 'ftp'" in e for e in errors)
    assert any("missing" in e for e in errors)


# ---------------------------------------------------------------------------------------------
# Redirect policy, name and length gates
# ---------------------------------------------------------------------------------------------
def test_same_host_redirect_followed_and_recorded(tmp_path: Path, fake: FakeHTTPS) -> None:
    calls: list[Path] = []
    rec = fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan(calls))
    assert fake.requested == [START, FINAL]
    assert rec["final_url"] == FINAL and rec["redirects"] == [f"302 {FINAL}"]
    assert rec["sha256"] == hashlib.sha256(GOOD).hexdigest() and rec["tofu"] is True
    assert rec["hash_verified_against"].startswith("trust-on-first-use pin (first fetch")
    assert calls == [tmp_path / "third_party" / "_downloads" / NAME]  # archive scanned before extraction
    dest = tmp_path / "third_party" / "amd_isa_xml"
    assert (dest / "LICENSE.txt").read_bytes() == b"licence text\n"
    by_name = {m["name"]: m for m in rec["members"]}
    assert set(by_name) == {"LICENSE.txt", "amdgpu_isa_rdna2.xml"}
    assert by_name["LICENSE.txt"]["sha256"] == hashlib.sha256(b"licence text\n").hexdigest()


@pytest.mark.parametrize("location", [
    "https://evil.example/download/" + NAME,
    "https://gpuopen.com.evil.example/download/" + NAME,
    "https://evil.example@gpuopen.com/download/" + NAME,
    "https://gpuopen.com:8443/download/" + NAME,
    "http://gpuopen.com/download/" + NAME,
])
def test_cross_host_or_downgrade_redirect_rejected(tmp_path: Path, fake: FakeHTTPS, location: str) -> None:
    fake.routes[START] = redirect_to(location)
    fake.routes[location] = serve(GOOD)
    with pytest.raises(fd.FetchError, match="redirect 302 .* rejected"):
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan())
    assert fake.requested == [START]  # the redirect target was never requested
    assert not (tmp_path / "third_party").exists()  # nothing downloaded, nothing extracted


def test_final_url_outside_allowed_hosts_rejected(tmp_path: Path, fake: FakeHTTPS) -> None:
    fake.served_url_override[FINAL] = "https://cdn.example/" + NAME  # e.g. a rewriting proxy
    with pytest.raises(fd.FetchError, match="outside the allowed hosts"):
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan())


def test_content_length_mismatch_rejected_and_reported(tmp_path: Path, fake: FakeHTTPS) -> None:
    fake.routes[FINAL] = serve(GOOD + b"x")
    with pytest.raises(fd.FetchError) as ei:
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan())
    msg = str(ei.value)
    assert f"Content-Length={len(GOOD) + 1}" in msg and NAME in msg and "fail closed" in msg
    assert not (tmp_path / "third_party").exists()


def test_missing_content_length_rejected(tmp_path: Path, fake: FakeHTTPS) -> None:
    fake.routes[FINAL] = (200, {"Content-Type": "application/zip"}, GOOD)
    with pytest.raises(fd.FetchError, match="Content-Length=<none>"):
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan())


def test_renamed_file_rejected_and_reported(tmp_path: Path, fake: FakeHTTPS) -> None:
    newer = "https://gpuopen.com/download/AMD_GPU_MR_ISA_XML_2027_01_01.zip"
    fake.routes[START] = redirect_to(newer)
    fake.routes[newer] = serve(GOOD)
    with pytest.raises(fd.FetchError, match="AMD_GPU_MR_ISA_XML_2027_01_01.zip"):
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan())


def test_content_disposition_name_mismatch_rejected(tmp_path: Path, fake: FakeHTTPS) -> None:
    fake.routes[FINAL] = serve(GOOD, extra={"Content-Disposition": 'attachment; filename="other.zip"'})
    with pytest.raises(fd.FetchError, match="other.zip"):
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan())


def test_short_body_rejected(tmp_path: Path, fake: FakeHTTPS) -> None:
    fake.routes[FINAL] = serve(GOOD[:-10], length=str(len(GOOD)))
    with pytest.raises(fd.FetchError, match="received"):
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan())


def test_unclean_defender_scan_rejects_before_extraction(tmp_path: Path, fake: FakeHTTPS) -> None:
    with pytest.raises(fd.FetchError, match="did not come back clean"):
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=lambda p: {"ran": True, "clean": False, "exit_code": 2})
    assert not (tmp_path / "third_party" / "amd_isa_xml").exists()
    assert not (tmp_path / "third_party" / "_downloads" / NAME).exists()  # the flagged archive is not kept


def test_first_pin_requires_defender_scan(tmp_path: Path, fake: FakeHTTPS) -> None:
    # --no-scan (scan=None) may never create a TOFU pin; it is refused before any request is made.
    with pytest.raises(fd.FetchError, match="requires the Defender scan"):
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=None)
    assert fake.requested == [] and not (tmp_path / "third_party").exists()
    # Once a scanned fetch has pinned the bytes, re-verifying them with --no-scan is allowed (and recorded).
    first = fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan())
    again = fd.gpuopen_fetch(entry(), first, root=tmp_path, scan=None, force=True)
    assert again["sha256"] == first["sha256"] and again["defender_archive"] == {"ran": False, "reason": "--no-scan"}


def test_declared_size_limit_checked_before_hashing_or_extracting(tmp_path: Path, fake: FakeHTTPS,
                                                                  monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(fd, "GPUOPEN_MAX_UNCOMPRESSED", 16)  # GOOD declares more than 16 bytes
    hashed: list[str] = []
    real_sha256 = fd.hashlib.sha256

    def spy(*a, **k):  # zip_members must not start hashing members of an over-size archive
        hashed.append("x")
        return real_sha256(*a, **k)

    monkeypatch.setattr(fd.hashlib, "sha256", spy)
    with pytest.raises(fd.FetchError, match="exceed"):
        fd.gpuopen_fetch(entry(), None, root=tmp_path, scan=clean_scan())
    assert len(hashed) == 1  # only the whole-archive digest, no member digests
    assert not (tmp_path / "third_party" / "amd_isa_xml").exists()


# ---------------------------------------------------------------------------------------------
# TOFU pin in config/deps.lock.json (through main(), with every path redirected into tmp_path)
# ---------------------------------------------------------------------------------------------
@pytest.fixture
def sandbox(tmp_path: Path, monkeypatch: pytest.MonkeyPatch, fake: FakeHTTPS) -> dict:
    (tmp_path / "config").mkdir()
    manifest = tmp_path / "config" / "deps.manifest.json"
    manifest.write_text(json.dumps({"gpuopen": [entry()]}), encoding="utf-8")
    lock = tmp_path / "config" / "deps.lock.json"
    monkeypatch.setattr(fd, "ROOT", tmp_path)
    monkeypatch.setattr(fd, "MANIFEST", manifest)
    monkeypatch.setattr(fd, "LOCK", lock)
    monkeypatch.setattr(fd, "DL_CACHE", tmp_path / "third_party" / "_downloads")
    monkeypatch.setattr(fd, "FORCE", False)
    monkeypatch.setattr(fd, "authenticode_report", lambda p: {"pe_files": 0, "signers": {}, "not_valid": []})
    monkeypatch.setattr(fd, "defender_scan", clean_scan())
    return {"lock": lock, "fake": fake}


def read_pin(lock: Path) -> dict:
    return json.loads(lock.read_text(encoding="utf-8"))["artifacts"][KEY]


def test_tofu_pin_written_once_and_later_mismatch_fails(sandbox: dict, capsys: pytest.CaptureFixture) -> None:
    lock, fake = sandbox["lock"], sandbox["fake"]
    assert fd.main(["--only", "gpuopen"]) == 0
    first = read_pin(lock)
    assert first["tofu"] is True and first["sha256"] == hashlib.sha256(GOOD).hexdigest()
    assert first["url"] == START and first["final_url"] == FINAL and first["content_length"] == len(GOOD)
    assert first["defender"]["clean"] is True and first["defender_archive"]["clean"] is True

    # Re-run: the cached archive still equals the pin, so no request is made and the pin is untouched.
    n = len(fake.requested)
    assert fd.main(["--only", "gpuopen"]) == 0
    assert len(fake.requested) == n
    assert read_pin(lock)["pinned_at"] == first["pinned_at"] and read_pin(lock)["sha256"] == first["sha256"]

    # Forced re-download of the same bytes verifies against the pin; the pin itself is not rewritten.
    assert fd.main(["--only", "gpuopen", "--force"]) == 0
    again = read_pin(lock)
    assert len(fake.requested) > n
    assert again["sha256"] == first["sha256"] and again["pinned_at"] == first["pinned_at"]
    assert again["hash_verified_against"] == "trust-on-first-use pin recorded in this lock"

    # The server now serves different bytes (same name, same length): the fetch fails, the pin stays.
    fake.routes[FINAL] = serve(OTHER)
    capsys.readouterr()
    assert fd.main(["--only", "gpuopen", "--force"]) == 1
    assert "TOFU PIN MISMATCH" in capsys.readouterr().out
    assert read_pin(lock)["sha256"] == first["sha256"]


def test_unclean_extracted_tree_scan_records_no_pin(sandbox: dict, monkeypatch: pytest.MonkeyPatch,
                                                     capsys: pytest.CaptureFixture) -> None:
    def scan(p: Path) -> dict:  # the archive scans clean, the extracted tree does not
        clean = p.suffix == ".zip"
        return {"ran": True, "exit_code": 0 if clean else 2, "clean": clean, "summary": "fake"}

    monkeypatch.setattr(fd, "defender_scan", scan)
    assert fd.main(["--only", "gpuopen"]) == 1
    assert "did not come back clean" in capsys.readouterr().out
    assert KEY not in json.loads(sandbox["lock"].read_text(encoding="utf-8"))["artifacts"]


def test_prior_record_without_valid_pin_is_refused(tmp_path: Path, fake: FakeHTTPS) -> None:
    with pytest.raises(fd.FetchError, match="no valid TOFU pin"):
        fd.gpuopen_fetch(entry(), {"kind": "gpuopen", "sha256": "abc"}, root=tmp_path, scan=clean_scan())


def test_manifest_error_stops_main_before_any_fetch(sandbox: dict) -> None:
    fd.MANIFEST.write_text(json.dumps({"gpuopen": [entry(tofu=False)]}), encoding="utf-8")
    assert fd.main([]) == 2
    assert sandbox["fake"].requested == [] and not sandbox["lock"].exists()


# ---------------------------------------------------------------------------------------------
# Archive member safety (safe_extract is shared with the nuget / github_release kinds)
# ---------------------------------------------------------------------------------------------
HOSTILE = ["../evil.txt", "a/../../evil.txt", "/abs.txt", "//srv/share/evil.txt", "C:/Windows/evil.dll",
           "C:evil.txt", "a/CON.txt", "trailingdot./x.txt"]


@pytest.mark.parametrize("bad", HOSTILE)
def test_safe_extract_rejects_hostile_member_before_writing(tmp_path: Path, bad: str) -> None:
    z = tmp_path / "x.zip"
    z.write_bytes(make_zip({"ok.txt": b"fine", bad: b"pwned"}))
    dest = tmp_path / "out"
    with pytest.raises(fd.FetchError, match="zip-slip"):
        fd.safe_extract(z, dest)
    assert not dest.exists()  # validated up front: not even the harmless member was written
    assert not (tmp_path / "evil.txt").exists()


def test_safe_extract_rejects_raw_backslash_traversal(tmp_path: Path) -> None:
    # zipfile turns '\\' into '/' when writing, so patch the stored name bytes to get a raw '..\\'.
    data = make_zip({"..Xevil.txt": b"pwned"}).replace(b"..Xevil.txt", b"..\\evil.txt")
    assert b"..\\evil.txt" in data
    z = tmp_path / "x.zip"
    z.write_bytes(data)
    # On Windows zipfile also maps os.sep to '/' when reading; elsewhere the raw name comes through.
    assert zipfile.ZipFile(z).namelist() in (["..\\evil.txt"], ["../evil.txt"])
    with pytest.raises(fd.FetchError, match="zip-slip"):
        fd.safe_extract(z, tmp_path / "out")


def test_safe_extract_enforces_uncompressed_size_limit(tmp_path: Path) -> None:
    z = tmp_path / "x.zip"
    z.write_bytes(make_zip({"big.bin": b"\0" * 4096}))
    with pytest.raises(fd.FetchError, match="exceed"):
        fd.safe_extract(z, tmp_path / "out", max_bytes=1024)


@pytest.mark.parametrize("bad", ["../evil.txt", "C:/Windows/evil.dll", "/abs.txt"])
def test_hostile_archive_from_gpuopen_is_never_pinned(tmp_path: Path, fake: FakeHTTPS, bad: str) -> None:
    hostile = make_zip({"LICENSE.txt": b"x", bad: b"pwned"})
    fake.routes[FINAL] = serve(hostile)
    with pytest.raises(fd.FetchError, match="zip-slip"):
        fd.gpuopen_fetch(entry(length=len(hostile)), None, root=tmp_path, scan=clean_scan())
    assert not (tmp_path / "third_party" / "amd_isa_xml").exists()
