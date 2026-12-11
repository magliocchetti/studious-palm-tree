"""Child processes of the campaign.

Every child gets CREATE_NEW_PROCESS_GROUP, so a Ctrl+C typed in the campaign's console does not end it: the child
finishes its step and the campaign stops after it (Ctrl+C handling starts disabled in a new process group, MS Learn
"CreateProcess" / "Process Creation Flags"). One exception: vi_tune re-enables its own Ctrl+C handling after each
direct launch (tools/vi_tune/main.cpp CtrlCShieldedLauncher), and its handler only asks it to stop after the current
run - no effect on `vi_tune run`, a clean stop for `vi_tune sweep`. A child that supports it (vi_tune sweep) can also
be asked to stop with CTRL_BREAK_EVENT, which vi_tune handles like Ctrl+C (finish the current run, restore, stay
resumable). The only process the campaign ever terminates is its own child after its own timeout.
"""
from __future__ import annotations

import os
import signal
import subprocess
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable

from . import winapi

CREATE_NEW_PROCESS_GROUP = 0x00000200  # winbase.h; subprocess.CREATE_NEW_PROCESS_GROUP on Windows


@dataclass
class CommandResult:
    argv: list[str]
    exit_code: int | None
    seconds: float
    stdout_path: Path | None = None
    stderr_path: Path | None = None
    cpu_s: float | None = None
    timed_out: bool = False
    stop_forwarded: bool = False
    error: str = ""

    def stdout(self) -> str:
        return _read(self.stdout_path)

    def stderr(self) -> str:
        return _read(self.stderr_path)


def _read(p: Path | None) -> str:
    if not p or not p.exists():
        return ""
    return p.read_text(encoding="utf-8", errors="replace")


@dataclass
class Running:
    """A started child: wait() returns its CommandResult."""
    argv: list[str]
    pid: int
    popen: subprocess.Popen | None
    started: float
    stdout_path: Path | None
    stderr_path: Path | None
    cpu: winapi.ChildCpu | None = None
    _files: list = field(default_factory=list)
    result: CommandResult | None = None  # set by wait(), or at once when the child could not start
    start_failed: bool = False

    def poll(self) -> int | None:
        return self.popen.poll() if self.popen else (self.result.exit_code if self.result else None)

    def wait(self, timeout_s: float | None = None, stop_requested: Callable[[], bool] | None = None,
             forward_stop: bool = False) -> CommandResult:
        if self.result is not None:
            return self.result
        assert self.popen is not None
        deadline = None if timeout_s is None else self.started + timeout_s
        timed_out = forwarded = False
        while self.popen.poll() is None:
            if forward_stop and not forwarded and stop_requested and stop_requested():
                forwarded = ctrl_break(self.pid)
            if deadline is not None and time.monotonic() >= deadline:
                timed_out = True
                self.popen.kill()  # TerminateProcess on our own child only
                self.popen.wait()
                break
            time.sleep(0.2)
        seconds = time.monotonic() - self.started
        for f in self._files:
            f.close()
        cpu_s = self.cpu.seconds() if self.cpu else None
        if self.cpu:
            self.cpu.close()
        self.result = CommandResult(self.argv, self.popen.returncode, seconds, self.stdout_path, self.stderr_path,
                                    cpu_s, timed_out, forwarded)
        return self.result


def ctrl_break(pid: int) -> bool:
    try:
        os.kill(pid, signal.CTRL_BREAK_EVENT)  # GenerateConsoleCtrlEvent to the child's own process group
        return True
    except (OSError, AttributeError, ValueError):
        return False


class Runner:
    """Starts children with the campaign environment; stdout/stderr go to files in the measurement directory."""

    def __init__(self, env: dict[str, str], cwd: Path):
        self.env = env
        self.cwd = cwd

    def start(self, argv: list[str], *, log_dir: Path, name: str, env: dict[str, str] | None = None) -> Running:
        log_dir.mkdir(parents=True, exist_ok=True)
        out_p, err_p = log_dir / f"{name}.stdout.txt", log_dir / f"{name}.stderr.txt"
        out_f, err_f = open(out_p, "wb"), open(err_p, "wb")
        started = time.monotonic()
        try:
            p = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=out_f, stderr=err_f, cwd=str(self.cwd),
                                 env=env or self.env, creationflags=CREATE_NEW_PROCESS_GROUP)
        except OSError as e:
            out_f.close()
            err_f.close()
            r = Running(argv, 0, None, started, out_p, err_p, start_failed=True)
            r.result = CommandResult(argv, None, 0.0, out_p, err_p, error=f"cannot start: {e}")
            return r
        return Running(argv, p.pid, p, started, out_p, err_p, winapi.ChildCpu(p.pid), [out_f, err_f])

    def run(self, argv: list[str], *, log_dir: Path, name: str, timeout_s: float | None = None,
            env: dict[str, str] | None = None, stop_requested: Callable[[], bool] | None = None,
            forward_stop: bool = False) -> CommandResult:
        return self.start(argv, log_dir=log_dir, name=name, env=env).wait(timeout_s, stop_requested, forward_stop)
