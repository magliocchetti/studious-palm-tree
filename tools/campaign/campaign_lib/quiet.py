"""Quiet-machine classification for the campaign preflight (OA-6 protocol, docs/PHASE1_DESIGN.md "campaign":
AC power, `wsl --shutdown`, apps closed, no Defender scan, 10 minutes idle, archived `vi_tune doctor --json`).

The campaign never fixes anything: it lists what makes a run NOT QUIET and the owner decides. Process detection is by
image name from a Toolhelp snapshot (nothing is opened). The lists below are heuristics (known CPU/GPU/IO-heavy
interactive apps and background VMs), not a measurement of their load; the system CPU busy share during the idle
wait is the measured complement.
"""
from __future__ import annotations

# Category -> image names (case-insensitive). Every match makes the run NOT QUIET.
NOISY_PROCESSES: dict[str, tuple[str, ...]] = {
    "VS Code": ("code.exe", "code - insiders.exe"),
    "Visual Studio": ("devenv.exe",),
    "Microsoft Edge": ("msedge.exe",),
    "Google Chrome": ("chrome.exe",),
    "Firefox": ("firefox.exe",),
    "Brave": ("brave.exe",),
    "Opera": ("opera.exe",),
    "Microsoft Teams": ("ms-teams.exe", "teams.exe", "msteams.exe"),
    "Microsoft Outlook": ("outlook.exe", "olk.exe"),
    "Zoom": ("zoom.exe",),
    "Slack": ("slack.exe",),
    "Discord": ("discord.exe",),
    "Spotify": ("spotify.exe",),
    # The WSL 2 VM shows up as vmmem / vmmemWSL (the image names vi_telemetry's heuristic also watches).
    "WSL 2 VM": ("vmmem", "vmmem.exe", "vmmemwsl", "vmmemwsl.exe"),
    "Docker Desktop": ("docker desktop.exe", "com.docker.backend.exe"),
    "Other virtual machines": ("virtualboxvm.exe", "vmware-vmx.exe"),
    "Build tools": ("cl.exe", "link.exe", "ninja.exe", "msbuild.exe", "ctest.exe", "cmake.exe", "dxc.exe"),
    "Game launchers / stores": ("steam.exe", "steamwebhelper.exe", "epicgameslauncher.exe", "battle.net.exe"),
    "Screen recording / streaming": ("obs64.exe",),
}
# Present on most machines and usually light; recorded as a caveat, never as a NOT QUIET reason.
CAVEAT_PROCESSES: dict[str, tuple[str, ...]] = {
    "OneDrive sync client": ("onedrive.exe",),
}

QUIET_IDLE_MINUTES = 10  # OA-6
# Heuristic threshold (not from a source): mean system CPU busy share above this during the idle sample is reported.
IDLE_BUSY_LIMIT = 0.10


def match_processes(processes: list[dict] | None, table: dict[str, tuple[str, ...]],
                    exclude_pids: set[int] | None = None) -> dict[str, dict[str, int]]:
    """{category: {image name: count}} for every running process whose image name is in `table`."""
    out: dict[str, dict[str, int]] = {}
    if not processes:
        return out
    lookup = {name: cat for cat, names in table.items() for name in names}
    for p in processes:
        if exclude_pids and p.get("pid") in exclude_pids:
            continue
        name = str(p.get("name", ""))
        cat = lookup.get(name.lower())
        if cat:
            out.setdefault(cat, {})
            out[cat][name] = out[cat].get(name, 0) + 1
    return out


def _describe(matches: dict[str, dict[str, int]]) -> str:
    parts = []
    for cat in sorted(matches):
        imgs = ", ".join(f"{n} x{c}" for n, c in sorted(matches[cat].items()))
        parts.append(f"{cat} ({imgs})")
    return "; ".join(parts)


def doctor_check(doctor: dict | None, check_id: str) -> dict | None:
    if not doctor:
        return None
    for c in doctor.get("checks", []) or []:
        if c.get("id") == check_id:
            return c
    return None


def classify(*, mode: str, processes: list[dict] | None, power: dict | None, doctor: dict | None,
             doctor_error: str | None, idle_minutes: float, idle_busy: float | None,
             exclude_pids: set[int] | None = None) -> dict:
    """quiet = no reason found. `mode` is "quick" or "full" (a quick run is a smoke test whatever this says)."""
    reasons: list[str] = []
    caveats: list[str] = []

    noisy = match_processes(processes, NOISY_PROCESSES, exclude_pids)
    if not processes:  # None, or an empty snapshot (a running system always lists processes)
        reasons.append("the process list could not be read, so open apps cannot be ruled out")
    elif noisy:
        reasons.append("apps / background work running: " + _describe(noisy))
    light = match_processes(processes, CAVEAT_PROCESSES, exclude_pids)
    if light:
        caveats.append("running (not counted against quietness): " + _describe(light))

    if not power or power.get("error") is not None:
        reasons.append("AC power state unknown (GetSystemPowerStatus failed)")
    else:
        if power.get("ac_online") is not True:
            reasons.append("not on AC power" if power.get("ac_online") is False else "AC power state unknown")
        if power.get("battery_saver_on"):
            reasons.append("battery saver is on")

    if doctor is None:
        reasons.append("vi_tune doctor failed" + (f" ({doctor_error})" if doctor_error else "") +
                       ": Defender and WSL state unknown")
    else:
        bg = doctor.get("background") or {}
        if bg.get("wsl_vm_running"):
            reasons.append("the WSL 2 VM is running (doctor heuristic): run `wsl --shutdown` before a quiet run")
        d = doctor_check(doctor, "defender")
        if d is None:
            reasons.append("vi_tune doctor reported no Defender check: Defender state unknown")
        elif d.get("status") not in ("ok", "info"):
            reasons.append("Microsoft Defender looks busy (doctor: " + str(d.get("summary", "")) + ")")
        j = doctor_check(doctor, "journal")
        if j and j.get("status") == "block":
            caveats.append("the owner's vi_tune undo journal has pending entries (doctor: " + str(j.get("summary")) +
                           "); run `vi_tune recover` - the campaign uses its own data directory")
        disp = doctor_check(doctor, "displays")
        if disp and disp.get("status") == "warn":
            caveats.append("displays: " + str(disp.get("summary", "")))
        pm = (doctor.get("power") or {}).get("effective_power_mode")
        caveats.append(f"effective power mode at preflight: {pm or 'unknown'} (recorded, never changed)")

    if idle_minutes < QUIET_IDLE_MINUTES:
        reasons.append(f"idle wait {idle_minutes:g} min < {QUIET_IDLE_MINUTES} min (OA-6 protocol)")
    if idle_busy is not None and idle_busy > IDLE_BUSY_LIMIT:
        reasons.append(f"system CPU busy {100 * idle_busy:.1f} % during the idle sample (heuristic limit "
                       f"{100 * IDLE_BUSY_LIMIT:.0f} %)")
    caveats.append("lid state is not checked (keep the lid open, OA-6)")
    return {"mode": mode, "quiet": not reasons, "reasons": reasons, "caveats": caveats,
            "noisy_processes": noisy, "idle_minutes": idle_minutes, "idle_cpu_busy": idle_busy}


def new_noise(before: dict[str, dict[str, int]], after_processes: list[dict] | None,
              exclude_pids: set[int] | None = None) -> list[str]:
    """Noisy categories present after the run that were absent at preflight."""
    after = match_processes(after_processes, NOISY_PROCESSES, exclude_pids)
    return sorted(cat for cat in after if cat not in before)


def banner(mode: str, quiet: bool) -> str:
    if mode == "quick":
        return "SMOKE"
    return "QUIET" if quiet else "NOT QUIET"
