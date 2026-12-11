"""Offline tests for tools/fetch_deps.py's Authenticode check and GitHub release asset lookup.

No network and no real PowerShell, gh or MpCmdRun: subprocess.run is replaced by fakes that return
canned output.
"""
from __future__ import annotations

import importlib.util
import json
import subprocess
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("vi_fetch_deps_checks_under_test", REPO / "tools" / "fetch_deps.py")
assert _spec is not None and _spec.loader is not None
fd = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(fd)


def fake_run(monkeypatch: pytest.MonkeyPatch, returncode: int = 0, stdout: str = "", stderr: str = "") -> dict:
    seen: dict = {}

    def run(argv, *args, **kwargs):
        seen["argv"], seen["env"] = list(argv), kwargs.get("env")
        return subprocess.CompletedProcess(argv, returncode, stdout, stderr)

    monkeypatch.setattr(fd.subprocess, "run", run)
    return seen


# ---------------------------------------------------------------------------------------------
# authenticode_report
# ---------------------------------------------------------------------------------------------
def test_authenticode_root_reaches_powershell_through_the_environment(tmp_path: Path,
                                                                      monkeypatch: pytest.MonkeyPatch) -> None:
    root = tmp_path / "it's $here"  # an apostrophe ended the old single-quoted -LiteralPath literal
    monkeypatch.setenv("PSModulePath", "C:\\fake\\PowerShell\\7\\Modules")
    seen = fake_run(monkeypatch, stdout=(f"Valid|CN=Example Signer, O=Example Corp, C=US|{root / 'bin' / 'a.dll'}\n"
                                         f"NotSigned||{root / 'b.exe'}\n\n"))
    rep = fd.authenticode_report(root)
    assert rep["pe_files"] == 2
    assert rep["signers"] == {"Valid: Example Corp": 1, "NotSigned: <unsigned>": 1}
    assert len(rep["not_valid"]) == 1 and rep["not_valid"][0].startswith("NotSigned: ")
    assert seen["argv"][0] == "powershell.exe" and "-NonInteractive" in seen["argv"]
    script = seen["argv"][-1]
    assert str(root) not in script and f"$env:{fd.AUTHENTICODE_ROOT_ENV}" in script
    assert seen["env"][fd.AUTHENTICODE_ROOT_ENV] == str(root)
    # An inherited PowerShell 7 module path stops Windows PowerShell from loading Get-AuthenticodeSignature.
    # On Windows os.environ stores the name upper-cased ("PSMODULEPATH"): no spelling of it may remain.
    assert not [k for k in seen["env"] if k.upper() == "PSMODULEPATH"], sorted(seen["env"])


def test_authenticode_empty_tree_is_zero_pe_files(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    fake_run(monkeypatch, stdout="")
    assert fd.authenticode_report(tmp_path) == {"pe_files": 0, "signers": {}, "not_valid": []}


@pytest.mark.parametrize("returncode, stdout, stderr, needle", [
    (1, "", "Get-ChildItem : Cannot find path", "PowerShell exit code 1"),
    (1, "Valid|CN=x|C:\\t\\a.dll\n", "At line:1 char:1 ParserError", "PowerShell exit code 1"),
    # What Windows PowerShell printed when Microsoft.PowerShell.Security could not be loaded: no status.
    (0, "||C:\\t\\a.dll\n", "", "unparseable"),
    (0, "WARNING: something\n", "", "unparseable"),
    (0, "Valid|CN=x|\n", "", "unparseable"),
])
def test_authenticode_fails_closed(tmp_path: Path, monkeypatch: pytest.MonkeyPatch, returncode: int, stdout: str,
                                   stderr: str, needle: str) -> None:
    fake_run(monkeypatch, returncode, stdout, stderr)
    with pytest.raises(fd.FetchError, match=needle):
        fd.authenticode_report(tmp_path)


def test_authenticode_fails_closed_when_powershell_cannot_start(tmp_path: Path,
                                                                monkeypatch: pytest.MonkeyPatch) -> None:
    def run(*args, **kwargs):
        raise FileNotFoundError(2, "The system cannot find the file specified")

    monkeypatch.setattr(fd.subprocess, "run", run)
    with pytest.raises(fd.FetchError, match="could not run"):
        fd.authenticode_report(tmp_path)


# ---------------------------------------------------------------------------------------------
# github_release: a missing asset is a named failure, not an empty "FAIL <key>: "
# ---------------------------------------------------------------------------------------------
def test_missing_release_asset_fails_with_its_name(tmp_path: Path, monkeypatch: pytest.MonkeyPatch,
                                                   capsys: pytest.CaptureFixture) -> None:
    (tmp_path / "config").mkdir()
    manifest = tmp_path / "config" / "deps.manifest.json"
    manifest.write_text(json.dumps({"github_release": [
        {"repo": "example/tool", "tag": "v1.0", "asset": "tool-1.0.zip", "dest": "third_party/tool"}]}),
        encoding="utf-8")
    monkeypatch.setattr(fd, "ROOT", tmp_path)
    monkeypatch.setattr(fd, "MANIFEST", manifest)
    monkeypatch.setattr(fd, "LOCK", tmp_path / "config" / "deps.lock.json")
    monkeypatch.setattr(fd, "DL_CACHE", tmp_path / "third_party" / "_downloads")
    monkeypatch.setattr(fd, "http_get", lambda url: pytest.fail("nothing may be downloaded"))
    seen = fake_run(monkeypatch, stdout=json.dumps({"assets": [{"name": "tool-1.0-src.zip"}]}))
    assert fd.main([]) == 1
    assert seen["argv"][:2] == ["gh", "api"]
    out = capsys.readouterr().out
    assert "FAIL example/tool@v1.0: release example/tool@v1.0 has no asset named 'tool-1.0.zip'" in out
    assert "tool-1.0-src.zip" in out
    assert json.loads((tmp_path / "config" / "deps.lock.json").read_text(encoding="utf-8")) == {"artifacts": {}}
