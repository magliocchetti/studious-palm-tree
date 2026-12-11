#!/usr/bin/env python3
"""Deterministic, no-admin MSVC build environment for studious-palm-tree.

Composes: Visual Studio (vswhere -> vcvars64) + Windows SDK (installed kit if present, otherwise the
official Microsoft.Windows.SDK.CPP NuGet packages fetched by tools/fetch_deps.py) + venv CMake/Ninja.

Usage:
  python tools/devenv.py --print            # show resolved toolchain as JSON
  python tools/devenv.py -- <command ...>   # run a command inside the environment
  python tools/devenv.py build [preset]     # configure + build + ctest (default preset: release)
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VSWHERE = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
VENV_SCRIPTS = ROOT / ".venv" / "Scripts"
CACHE = ROOT / "build" / ".devenv.json"


def _vs_install() -> Path:
    out = subprocess.run([str(VSWHERE), "-latest", "-products", "*", "-requires",
                          "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"],
                         capture_output=True, text=True).stdout.strip()
    if not out:
        raise SystemExit("devenv: no Visual Studio with MSVC x64 tools found (vswhere)")
    return Path(out.splitlines()[0])


def _vcvars_env(vs: Path) -> dict[str, str]:
    bat = vs / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
    # vcvars prints an error when no Windows SDK is registered but still sets the MSVC variables.
    p = subprocess.run(f'cmd /s /c ""{bat}" >nul 2>&1 & set"', capture_output=True, text=True, shell=True)
    env = {}
    for line in p.stdout.splitlines():
        if "=" in line and not line.startswith("="):
            k, v = line.split("=", 1)
            env[k.upper()] = v  # Windows env names are case-insensitive; normalize (vcvars emits "Path")
    if "VCTOOLSINSTALLDIR" not in env:
        raise SystemExit("devenv: vcvars64.bat did not yield VCToolsInstallDir")
    return env


def _nuget_sdk() -> dict | None:
    inc_root = ROOT / "third_party" / "winsdk" / "c" / "Include"
    lib_root = ROOT / "third_party" / "winsdk_x64" / "c"
    if not inc_root.is_dir() or not lib_root.is_dir():
        return None
    ver = sorted(d.name for d in inc_root.iterdir() if d.is_dir())[-1]
    inc = inc_root / ver
    bin_candidates = [ROOT / "third_party" / "winsdk" / "c" / "bin" / ver / "x64",
                      ROOT / "third_party" / "winsdk" / "c" / "bin" / "x64"]
    sdk_bin = next((b for b in bin_candidates if (b / "rc.exe").exists()), None)
    lib_dirs = [lib_root / "ucrt" / "x64", lib_root / "um" / "x64"]
    return {"version": ver,
            "include": [str(inc / s) for s in ("ucrt", "um", "shared", "winrt", "cppwinrt") if (inc / s).is_dir()],
            "lib": [str(d) for d in lib_dirs if d.is_dir()],
            "bin": str(sdk_bin) if sdk_bin else None, "source": "nuget"}


def environment() -> tuple[dict[str, str], dict]:
    vs = _vs_install()
    env = _vcvars_env(vs)
    info = {"vs": str(vs), "msvc": env.get("VCTOOLSVERSION", "?"), "sdk": None}
    if env.get("WINDOWSSDKDIR") and env.get("WINDOWSSDKVERSION"):
        info["sdk"] = {"source": "installed", "dir": env["WINDOWSSDKDIR"], "version": env["WINDOWSSDKVERSION"].strip("\\")}
    else:
        sdk = _nuget_sdk()
        if not sdk:
            raise SystemExit("devenv: no Windows SDK. Run: .venv/Scripts/python.exe -I tools/fetch_deps.py --only Windows.SDK")
        env["INCLUDE"] = ";".join(sdk["include"] + [env.get("INCLUDE", "")])
        env["LIB"] = ";".join(sdk["lib"] + [env.get("LIB", "")])
        if sdk["bin"]:
            env["PATH"] = sdk["bin"] + ";" + env["PATH"]
        env["VI_WINSDK_VERSION"] = sdk["version"]
        info["sdk"] = sdk
    # Toolchain-integrity overlay (see tools/security/toolchain_integrity.py + security/TOOLCHAIN_INTEGRITY.json):
    # official, SHA-256-verified copies of installed MSVC headers that were found corrupt. Never silent.
    overlay = ROOT / "build" / "toolchain_overlay" / "msvc_include"
    integ = ROOT / "security" / "TOOLCHAIN_INTEGRITY.json"
    overlay_toolset = json.loads(integ.read_text()).get("installed_toolset") if integ.exists() else None
    if overlay.is_dir() and any(overlay.rglob("*")) and overlay_toolset != env.get("VCTOOLSVERSION"):
        # Toolset changed (VS repaired/updated): the overlay belongs to another MSVC version - never mix.
        print(f"devenv: NOTE overlay is for MSVC {overlay_toolset}, active toolset is {env.get('VCTOOLSVERSION')}: "
              "overlay ignored. Re-run tools/security/toolchain_integrity.py.", file=sys.stderr)
    elif overlay.is_dir() and any(overlay.rglob("*")):
        env["INCLUDE"] = str(overlay) + ";" + env["INCLUDE"]
        files = sorted(q.relative_to(overlay).as_posix() for q in overlay.rglob("*") if q.is_file())
        info["msvc_header_overlay"] = files
        print(f"devenv: WARNING MSVC header overlay active for corrupt installed file(s): {files} "
              "-- repair Visual Studio (Installer > Repair), then delete build/toolchain_overlay/", file=sys.stderr)
    env["PATH"] = str(VENV_SCRIPTS) + ";" + env["PATH"]
    env["VI_ROOT"] = str(ROOT)
    return env, info


def run(cmd: list[str], env: dict[str, str]) -> int:
    # CreateProcess resolves argv[0] against the *parent* PATH, so resolve it against ours.
    exe = shutil.which(cmd[0], path=env["PATH"]) or cmd[0]
    print("+", " ".join(cmd), flush=True)
    return subprocess.run([exe, *cmd[1:]], env=env, cwd=ROOT).returncode


def main(argv: list[str]) -> int:
    env, info = environment()
    if not argv or argv[0] == "--print":
        print(json.dumps(info, indent=2))
        return 0
    if argv[0] == "--":
        return run(argv[1:], env)
    if argv[0] == "build":
        preset = argv[1] if len(argv) > 1 else "release"
        extra = argv[2:]
        for step in (["cmake", "--preset", preset, *extra],
                     ["cmake", "--build", "--preset", preset],
                     ["ctest", "--preset", preset]):
            rc = run(step, env)
            if rc:
                return rc
        return 0
    raise SystemExit(f"devenv: unknown args {argv}")


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
