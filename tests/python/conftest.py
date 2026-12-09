"""Shared fixtures for the stdlib-only Python tooling tests (run with: python -I -m pytest tests/python)."""
from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
TOOL_DIRS = [REPO / "tools" / "ingest_dump", REPO / "tools" / "ingest_ref_docs", REPO / "security"]
# `python -I` does not put script directories on sys.path; the tools are plain scripts, so make them
# importable by module name. Spawned ProcessPoolExecutor children inherit this sys.path.
for _d in TOOL_DIRS:
    if str(_d) not in sys.path:
        sys.path.insert(0, str(_d))


@pytest.fixture
def fake_defender(tmp_path: Path):
    """Factory for a Python stand-in for MpCmdRun.exe: exits with `code`, records argv to <script>.args."""

    def make(code: int) -> Path:
        p = tmp_path / f"fake_mpcmdrun_{code}.py"
        p.write_text(
            "import pathlib, sys\n"
            "pathlib.Path(sys.argv[0]).with_suffix('.args').write_text('\\n'.join(sys.argv[1:]), encoding='utf-8')\n"
            f"print('fake MpCmdRun: exit {code}')\n"
            f"sys.exit({code})\n", encoding="utf-8")
        return p

    return make


def run_script(script: Path, *args: str, timeout: int = 300) -> subprocess.CompletedProcess[str]:
    """Run a tool exactly as documented: isolated interpreter, script path, no sys.path tricks."""
    return subprocess.run([sys.executable, "-I", str(script), *args], capture_output=True, text=True,
                          timeout=timeout, encoding="utf-8", errors="replace", cwd=str(REPO), check=False)


def isolated_git_env() -> dict[str, str]:
    """git environment that ignores the user's global/system config (signing, hooks, templates)."""
    env = dict(os.environ)
    env.update({"GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": os.devnull, "GIT_TERMINAL_PROMPT": "0"})
    return env
