"""Offline tests for tools/security/toolchain_integrity.py: one-line errors with exit code 1 instead of
tracebacks, and package members confined to third_party/msvc_headers/<version>/.

No network, no vswhere, no Visual Studio: fetch(), vswhere and every output path are faked into tmp_path.
"""
from __future__ import annotations

import hashlib
import importlib.util
import io
import json
import random
import subprocess
import zipfile
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("vi_toolchain_integrity_under_test",
                                               REPO / "tools" / "security" / "toolchain_integrity.py")
assert _spec is not None and _spec.loader is not None
ti = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ti)

CHANNEL = "https://aka.ms/vs/18/stable/channel"
VSMAN = "https://example.invalid/vsman.json"
VSIX = "https://example.invalid/headers.vsix"
PKG = "Microsoft.VC.14.51.CRT.Headers.base"


def make_vsix(members: dict[str, bytes]) -> bytes:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        for name, data in members.items():
            z.writestr(zipfile.ZipInfo(name), data)
    return buf.getvalue()


def channel(manifest: bool = True) -> bytes:
    items = [{"type": "Bootstrapper", "payloads": [{"url": "https://example.invalid/boot"}]}]
    if manifest:
        items.append({"type": "Manifest", "payloads": [{"url": VSMAN}]})
    return json.dumps({"channelItems": items}).encode()


def vsman(vsix: bytes, pkg_id: str = PKG) -> bytes:
    return json.dumps({"packages": [{"id": pkg_id, "version": "14.51.36999", "payloads": [
        {"url": VSIX, "size": len(vsix), "sha256": hashlib.sha256(vsix).hexdigest().upper()}]}]}).encode()


@pytest.fixture
def sandbox(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> dict:
    root = tmp_path / "repo"
    monkeypatch.setattr(ti, "ROOT", root)
    monkeypatch.setattr(ti, "OVERLAY", root / "build" / "toolchain_overlay" / "msvc_include")
    monkeypatch.setattr(ti, "REPORT", root / "security" / "TOOLCHAIN_INTEGRITY.json")
    toolset = tmp_path / "VS" / "VC" / "Tools" / "MSVC" / "14.51.36231"
    (toolset / "include").mkdir(parents=True)
    monkeypatch.setattr(ti, "installed_toolset", lambda: toolset)
    served: dict[str, bytes] = {}

    def fetch(url: str) -> bytes:
        if url not in served:
            pytest.fail(f"unexpected fetch {url}")
        return served[url]

    monkeypatch.setattr(ti, "fetch", fetch)
    (root / "security").mkdir(parents=True)
    return {"root": root, "include": toolset / "include", "served": served, "tmp": tmp_path}


def serve(sb: dict, vsix: bytes, *, manifest: bool = True, pkg_id: str = PKG) -> None:
    sb["served"].update({CHANNEL: channel(manifest), VSMAN: vsman(vsix, pkg_id), VSIX: vsix})


def no_fetch(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(ti, "fetch", lambda url: pytest.fail("nothing may be downloaded"))


# ---------------------------------------------------------------------------------------------
# errors are one line and exit code 1
# ---------------------------------------------------------------------------------------------
def test_vswhere_printing_nothing_is_a_clear_error(monkeypatch: pytest.MonkeyPatch, capsys) -> None:
    monkeypatch.setattr(ti.subprocess, "run", lambda argv, **kw: subprocess.CompletedProcess(argv, 0, "\n", ""))
    no_fetch(monkeypatch)
    assert ti.main([]) == 1
    err = capsys.readouterr().err
    assert err.strip() == "[integrity] ERROR: vswhere reported no Visual Studio installation"


def test_missing_vswhere_is_a_clear_error(monkeypatch: pytest.MonkeyPatch, capsys) -> None:
    def run(argv, **kw):
        raise FileNotFoundError(2, "The system cannot find the file specified")

    monkeypatch.setattr(ti.subprocess, "run", run)
    no_fetch(monkeypatch)
    assert ti.main([]) == 1
    assert "[integrity] ERROR: cannot run vswhere" in capsys.readouterr().err


def test_channel_without_manifest_item_is_a_clear_error(sandbox: dict, capsys) -> None:
    serve(sandbox, make_vsix({"lib/include/a.h": b"int a;\n"}), manifest=False)
    assert ti.main([]) == 1
    assert "[integrity] ERROR: the channel has no Manifest item with a payload URL" in capsys.readouterr().err
    assert not ti.REPORT.exists()


def test_missing_package_names_the_package(sandbox: dict, capsys) -> None:
    serve(sandbox, make_vsix({"lib/include/a.h": b"int a;\n"}), pkg_id="Microsoft.VC.14.50.CRT.Headers.base")
    assert ti.main([]) == 1
    assert f"[integrity] ERROR: package {PKG} is not in the channel manifest" in capsys.readouterr().err
    assert not ti.REPORT.exists()


@pytest.mark.parametrize("version", ["../../evil", "14.51.36999/..", "C:14", "", None, 14.5, "\u0661\u0664.\u0665\u0661"])
def test_package_version_that_is_not_a_plain_number_is_refused(version) -> None:
    vsman = {"packages": [{"id": PKG, "version": version, "payloads": [{"url": "u"}]}]}
    with pytest.raises(ti.IntegrityError, match="unexpected version"):
        ti.find_package(vsman, PKG)
    vsman["packages"][0]["version"] = "14.51.36999"
    assert ti.find_package(vsman, PKG)["version"] == "14.51.36999"


# ---------------------------------------------------------------------------------------------
# containment
# ---------------------------------------------------------------------------------------------
@pytest.mark.parametrize("member", [
    "x/include//abs.h",            # include-relative "/abs.h": the drive root
    "x/include/D:/evil.h",         # include-relative "D:/evil.h": another drive
    "x/include/C:evil.h",          # drive-relative
    "x/include/../../evil.h",
    "x/include/sub/../../../evil.h",
    "x/include/a.h:stream",        # alternate data stream
])
def test_member_outside_the_header_directory_is_refused(sandbox: dict, capsys, member: str) -> None:
    serve(sandbox, make_vsix({"x/include/ok.h": b"int ok;\n", member: b"int evil;\n"}))
    assert ti.main([]) == 1
    assert "refusing" in capsys.readouterr().err
    assert not (sandbox["root"] / "third_party" / "msvc_headers").exists()  # checked before any write
    assert not list(sandbox["tmp"].rglob("evil.h")) and not ti.REPORT.exists()


def test_contained_rejects_escapes_and_keeps_plain_names(tmp_path: Path) -> None:
    base = tmp_path / "headers"
    assert ti.contained(base, "sub/a.h") == (base / "sub" / "a.h").resolve()
    for bad in ("", "/abs.h", "D:/evil.h", "C:evil.h", "../evil.h", "a//b.h", "a/\x00.h"):
        with pytest.raises(ti.IntegrityError):
            ti.contained(base, bad)


# ---------------------------------------------------------------------------------------------
# the normal path still works
# ---------------------------------------------------------------------------------------------
def test_corrupt_header_gets_an_overlay_and_a_report(sandbox: dict, capsys) -> None:
    official = {"vc/include/same.h": b"#pragma once\nint same;\n", "vc/include/sub/blob.h": b"int blob;\n" * 50}
    serve(sandbox, make_vsix(official))
    inc = sandbox["include"]
    (inc / "same.h").write_bytes(b"#pragma once\r\nint same;\r\n")  # CRLF only: identical
    (inc / "sub").mkdir()
    (inc / "sub" / "blob.h").write_bytes(random.Random(1).randbytes(4096))  # entropy ~8 bits/byte
    (inc / "local_only.h").write_bytes(b"int local;\n")
    assert ti.main([]) == 2
    report = json.loads(ti.REPORT.read_text(encoding="utf-8"))
    assert report["counts"] == {"identical": 1, "differs_text": 0, "CORRUPT": 1, "missing_locally": 0,
                                "extra_locally": 1}
    assert [c["file"] for c in report["corrupt"]] == ["sub/blob.h"]
    assert (ti.OVERLAY / "sub" / "blob.h").read_bytes() == official["vc/include/sub/blob.h"]
    assert (sandbox["root"] / "third_party" / "msvc_headers" / "14.51.36999" / "same.h").is_file()
    assert "CORRUPT sub/blob.h" in capsys.readouterr().out
