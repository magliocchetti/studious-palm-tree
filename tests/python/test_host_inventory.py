"""host_inventory.py --no-wsl: the WSL list is recorded as "not probed" and wsl.exe is never started; and
render_profile.py's title, which names the machine by the SystemFamily that host_inventory records.

Hermetic: main() runs with every external command faked (no PowerShell, powercfg, wsl.exe or devenv.py
is started); it only reads the committed config/deps.lock.json and security/TOOLCHAIN_INTEGRITY.json
and writes the profile into tmp_path.
"""
from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
from pathlib import Path

import pytest

from conftest import REPO

TOOLS = REPO / "tools" / "hw_probe"


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


hi = _load("vi_host_inventory_wsl_under_test", TOOLS / "host_inventory.py")
rp = _load("vi_render_profile_wsl_under_test", TOOLS / "render_profile.py")


@pytest.fixture
def commands(monkeypatch: pytest.MonkeyPatch) -> list[list[str]]:
    """Records every subprocess.run argv; only a faked wsl.exe produces output."""
    calls: list[list[str]] = []

    def run(argv, *args, **kwargs):
        argv = [str(a) for a in argv]
        calls.append(argv)
        if Path(argv[0]).name.lower() == "wsl.exe":  # never the real one
            listing = "NAME  STATE  VERSION\n* Fake  Stopped  2\n".encode("utf-16-le")
            return subprocess.CompletedProcess(argv, 0, listing, b"")
        empty = "" if kwargs.get("text") else b""
        return subprocess.CompletedProcess(argv, 0, empty, empty)

    monkeypatch.setattr(hi.subprocess, "run", run)
    monkeypatch.setattr(hi, "ps_json", lambda script: {"error": "faked"})
    monkeypatch.setattr(hi.shutil, "which", lambda name: None)
    return calls


def _starts_wsl(calls: list[list[str]]) -> bool:
    return any(Path(a[0]).name.lower() in ("wsl", "wsl.exe") for a in calls)


def test_no_wsl_records_not_probed_and_never_starts_wsl(tmp_path: Path, commands: list[list[str]]) -> None:
    prof = tmp_path / "hardware_profile.json"
    prof.write_text(json.dumps({"schema": "test"}), encoding="utf-8")
    assert hi.main(["--no-wsl", "--profile", str(prof)]) == 0
    assert commands and not _starts_wsl(commands)
    profile = json.loads(prof.read_text(encoding="utf-8"))
    assert profile["schema"] == "test"
    assert profile["host_environment"]["wsl"] == {"status": "not probed", "reason": "host_inventory.py --no-wsl"}
    # The rendered profile says "not probed" instead of inventing a value.
    lines = rp.render(profile).splitlines()
    assert "### host_environment.wsl" in lines and "| `status` | not probed |" in lines


def test_default_run_still_lists_wsl_distributions(tmp_path: Path, commands: list[list[str]]) -> None:
    prof = tmp_path / "hardware_profile.json"
    assert hi.main(["--profile", str(prof)]) == 0
    assert _starts_wsl(commands)
    assert json.loads(prof.read_text(encoding="utf-8"))["host_environment"]["wsl"] == [
        "NAME  STATE  VERSION", "* Fake  Stopped  2"]


def test_wsl_inventory_without_probe_starts_nothing(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(hi.subprocess, "run", lambda *a, **k: pytest.fail("no process may be started"))
    record = hi.wsl_inventory(False)
    assert record == hi.WSL_NOT_PROBED and record is not hi.WSL_NOT_PROBED


def test_render_title_uses_the_measured_system_family() -> None:
    """render_profile names the machine by host_inventory's Win32_ComputerSystem.SystemFamily."""
    title = "# HARDWARE PROFILE — Lenovo {} (Core Ultra 7 258V / Arc 140V)"
    measured = {"host_environment": {"system": {"SystemFamily": "Yoga Slim 7 14ILL10"}}}
    assert rp.render(measured).splitlines()[0] == title.format("Yoga Slim 7 14ILL10")
    for unknown in ({}, {"host_environment": {"system": {"error": "no output"}}},
                    {"host_environment": {"system": {"SystemFamily": " "}}}):
        assert rp.render(unknown).splitlines()[0] == title.format("Yoga Slim 7")
