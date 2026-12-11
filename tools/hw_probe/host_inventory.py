#!/usr/bin/env python3
"""Host environment inventory (read-only) merged into config/hardware_profile.json["host_environment"].

Complements the C++ hw_probe (which measures CPU/GPU/IO capabilities) with OS, firmware-visible
hardware identity, display mode, power state, installed toolchain, security posture and a
read-only check for a legal GTA V PC installation (recorded only; never modified).

Run: .venv/Scripts/python.exe -I tools/hw_probe/host_inventory.py [--profile config/hardware_profile.json] [--no-wsl]

--no-wsl skips the WSL distribution list (`wsl.exe -l -v`), the only step that runs wsl.exe: automated
runs (the measurement campaign) never start wsl.exe. The field then records "not probed".

Phase 1: the C++ probe's "phase1" object is only READ here (phase1_crosscheck compares a few of its keys with
the WMI view); host_inventory never writes or recomputes phase1 keys. Every repo / user-profile path in the
merged file is redacted to <repo> / <home> (redact_paths) so the profile stays publishable.
"""
from __future__ import annotations

import argparse
import json
import platform
import re
import shutil
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def ps_json(script: str):
    """Run a read-only PowerShell query and return parsed JSON (or an error record)."""
    p = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
                        f"$ErrorActionPreference='SilentlyContinue'; {script} | ConvertTo-Json -Depth 4 -Compress"],
                       capture_output=True, text=True, timeout=180)
    out = p.stdout.strip()
    if not out:
        return {"error": (p.stderr.strip() or "no output")[:300]}
    try:
        return json.loads(out)
    except json.JSONDecodeError:
        return {"error": "unparseable", "raw": out[:300]}


def cmd_version(args: list[str]) -> str | None:
    exe = shutil.which(args[0])
    if not exe:
        return None
    try:
        p = subprocess.run([exe, *args[1:]], capture_output=True, text=True, timeout=30)
        return (p.stdout or p.stderr).strip().splitlines()[0]
    except (OSError, subprocess.TimeoutExpired, IndexError):
        return None


def redact_paths(text: str, replacements) -> str:
    """Replace every spelling of each (path prefix, token) in JSON text, case-insensitively.

    Both the native (backslash) and the POSIX form of each prefix are replaced, as they appear inside JSON
    strings (escaped backslashes). Order matters: pass the repo root before the user profile that contains it.
    """
    for prefix, token in replacements:
        for form in (str(prefix), prefix.as_posix()):
            esc = json.dumps(form)[1:-1]  # as it appears inside JSON strings (escaped backslashes)
            text = re.sub(re.escape(esc), token, text, flags=re.IGNORECASE)
    return text


def _first(obj, *keys):
    """obj[k1][k2]... for nested dicts, else None."""
    for k in keys:
        if not isinstance(obj, dict):
            return None
        obj = obj.get(k)
    return obj


def phase1_crosscheck(profile: dict, inv: dict) -> dict:
    """Compare the WMI inventory with the C++ probe's phase1 keys (read-only: profile["phase1"] is not touched).

    Checks: OS build (Win32_OperatingSystem.BuildNumber vs phase1 RtlGetVersion build) and GPU driver
    (Win32_VideoController.DriverVersion of the probed adapter vs the DXGI UMD version). match is None when either
    side is unknown; a mismatch is recorded, never fixed.
    """
    p1 = profile.get("phase1") if isinstance(profile, dict) else None
    if not isinstance(p1, dict):
        return {"phase1_present": False, "checks": [], "mismatches": []}
    checks = []

    def add(name, wmi, probe):
        match = None if wmi in (None, "") or probe in (None, "") else str(wmi).strip() == str(probe).strip()
        checks.append({"name": name, "wmi": wmi, "phase1": probe, "match": match})

    osv = _first(p1, "telemetry", "environment", "os", "version")
    parts = osv.split(".") if isinstance(osv, str) else []
    add("os_build", _first(inv, "os", "BuildNumber"), parts[2] if len(parts) > 2 else None)

    gpus = inv.get("gpu")
    gpus = gpus if isinstance(gpus, list) else [gpus] if isinstance(gpus, dict) else []
    adapter = _first(p1, "telemetry", "environment", "adapter_description")
    named = [g for g in gpus if isinstance(g, dict) and adapter and g.get("Name") == adapter]
    pick = named[0] if named else (gpus[0] if gpus and isinstance(gpus[0], dict) else {})
    add("gpu_driver_version", pick.get("DriverVersion"), _first(p1, "summary", "umd_version"))
    return {"phase1_present": True, "checks": checks,
            "mismatches": [c["name"] for c in checks if c["match"] is False]}


WSL_NOT_PROBED = {"status": "not probed", "reason": "host_inventory.py --no-wsl"}


def wsl_inventory(probe: bool):
    """`wsl.exe -l -v` output lines, or WSL_NOT_PROBED (wsl.exe is not started) when probe is False."""
    if not probe:
        return dict(WSL_NOT_PROBED)
    return (subprocess.run(["wsl.exe", "-l", "-v"], capture_output=True).stdout.decode("utf-16-le", "ignore")
            .replace("\x00", "").strip().splitlines())


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--profile", default=str(ROOT / "config" / "hardware_profile.json"))
    ap.add_argument("--no-wsl", action="store_true",
                    help="do not start wsl.exe; record the WSL distribution list as not probed")
    args = ap.parse_args(argv)
    prof_path = Path(args.profile)
    profile = json.loads(prof_path.read_text(encoding="utf-8")) if prof_path.exists() else {}

    inv: dict = {"collected_utc": datetime.now(timezone.utc).isoformat(timespec="seconds")}
    inv["os"] = ps_json("Get-CimInstance Win32_OperatingSystem | Select-Object Caption,Version,BuildNumber,OSArchitecture")
    inv["system"] = ps_json("Get-CimInstance Win32_ComputerSystem | Select-Object Manufacturer,Model,SystemFamily,TotalPhysicalMemory")
    inv["bios"] = ps_json("Get-CimInstance Win32_BIOS | Select-Object Manufacturer,SMBIOSBIOSVersion,ReleaseDate")
    inv["cpu"] = ps_json("Get-CimInstance Win32_Processor | Select-Object Name,Caption,ProcessorId,NumberOfCores,NumberOfLogicalProcessors,MaxClockSpeed,L2CacheSize,L3CacheSize")
    inv["gpu"] = ps_json("Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion,DriverDate,PNPDeviceID,CurrentHorizontalResolution,CurrentVerticalResolution,CurrentRefreshRate,MaxRefreshRate,MinRefreshRate")
    inv["memory_modules"] = ps_json("Get-CimInstance Win32_PhysicalMemory | Select-Object Manufacturer,PartNumber,Capacity,Speed,ConfiguredClockSpeed,SMBIOSMemoryType")
    inv["disks"] = ps_json("Get-PhysicalDisk | Select-Object FriendlyName,MediaType,BusType,Size,HealthStatus")
    inv["volumes"] = ps_json("Get-Volume | Where-Object DriveLetter | Select-Object DriveLetter,FileSystem,Size,SizeRemaining")
    inv["npu_pnp"] = ps_json("Get-PnpDevice -PresentOnly | Where-Object { $_.FriendlyName -match 'AI Boost|\\bNPU\\b' } | Select-Object FriendlyName,Status,InstanceId")
    inv["defender"] = ps_json("Get-MpComputerStatus | Select-Object AMServiceEnabled,AntivirusEnabled,RealTimeProtectionEnabled,AntivirusSignatureVersion,AMProductVersion")
    inv["power"] = {
        "active_scheme": (subprocess.run(["powercfg", "/getactivescheme"], capture_output=True, text=True).stdout.strip()),
        "battery": ps_json("Get-CimInstance Win32_Battery | Select-Object Name,EstimatedChargeRemaining,BatteryStatus"),
        # Windows "Power mode" slider = overlay scheme on top of the base plan (powercfg shows only the base).
        "power_mode_overlay": ps_json(
            "$p=Get-ItemProperty 'HKLM:\\SYSTEM\\CurrentControlSet\\Control\\Power\\User\\PowerSchemes'; "
            "Add-Type -AssemblyName System.Windows.Forms; "
            "[pscustomobject]@{ac=$p.ActiveOverlayAcPowerScheme; dc=$p.ActiveOverlayDcPowerScheme; "
            "on_ac=([System.Windows.Forms.SystemInformation]::PowerStatus.PowerLineStatus -eq 'Online')}"),
    }
    names = {"961cc777-2547-4f9d-8174-7d86181b8a7a": "best_power_efficiency",
             "ded574b5-45a0-4f42-8737-46345c09c238": "best_performance",
             "00000000-0000-0000-0000-000000000000": "balanced"}
    ov = inv["power"]["power_mode_overlay"]
    if isinstance(ov, dict) and "ac" in ov:
        ov["ac_mode"] = names.get(str(ov.get("ac")).lower(), "unknown")
        ov["dc_mode"] = names.get(str(ov.get("dc")).lower(), "unknown")
    inv["wsl"] = wsl_inventory(not args.no_wsl)
    # Toolchain (as composed by tools/devenv.py)
    dev = subprocess.run([sys.executable, "-I", str(ROOT / "tools" / "devenv.py"), "--print"],
                         capture_output=True, text=True)
    try:
        inv["toolchain"] = json.loads(dev.stdout)
    except json.JSONDecodeError:
        inv["toolchain"] = {"error": dev.stderr[-300:]}
    venv = ROOT / ".venv" / "Scripts"
    inv["toolchain"]["cmake"] = cmd_version([str(venv / "cmake.exe"), "--version"])
    inv["toolchain"]["ninja"] = cmd_version([str(venv / "ninja.exe"), "--version"])
    inv["toolchain"]["python"] = platform.python_version()
    inv["toolchain"]["git"] = cmd_version(["git", "--version"])
    inv["toolchain"]["gh"] = cmd_version(["gh", "--version"])
    lock = ROOT / "config" / "deps.lock.json"
    if lock.exists():
        arts = json.loads(lock.read_text())["artifacts"]
        inv["toolchain"]["pinned_deps"] = {k: v.get("version") or v.get("tag") or v.get("ref") for k, v in arts.items()}
    integ = ROOT / "security" / "TOOLCHAIN_INTEGRITY.json"
    if integ.exists():
        r = json.loads(integ.read_text())
        inv["toolchain"]["msvc_header_integrity"] = {"counts": r["counts"],
                                                     "corrupt": [c["file"] for c in r["corrupt"]]}
    # GTA V PC (legal install) — read-only presence check; never modified.
    inv["gta_v_pc"] = ps_json(
        "$k=@('HKLM:\\SOFTWARE\\WOW6432Node\\Rockstar Games\\Grand Theft Auto V','HKLM:\\SOFTWARE\\WOW6432Node\\Rockstar Games\\GTAV Enhanced',"
        "'HKLM:\\SOFTWARE\\WOW6432Node\\Rockstar Games\\Launcher'); "
        "[pscustomobject]@{registry=@($k | Where-Object { Test-Path $_ }); "
        "paths=@('C:\\Program Files\\Rockstar Games','C:\\Program Files (x86)\\Steam\\steamapps\\common\\Grand Theft Auto V','C:\\Program Files\\Epic Games\\GTAV' | Where-Object { Test-Path $_ })}")

    inv["phase1_crosscheck"] = phase1_crosscheck(profile, inv)

    profile["host_environment"] = inv
    prof_path.parent.mkdir(parents=True, exist_ok=True)
    text = json.dumps(profile, indent=2)
    # Publishable + machine-independent: replace the repo root and user profile in every path.
    text = redact_paths(text, ((ROOT, "<repo>"), (Path.home(), "<home>")))
    json.loads(text)  # must still be valid JSON
    prof_path.write_text(text + "\n", encoding="utf-8", newline="\n")  # LF, as .gitattributes stores it
    print(f"[host_inventory] merged into {prof_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
