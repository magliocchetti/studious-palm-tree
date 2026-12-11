#!/usr/bin/env python3
"""Campaign M7 helper: do process-default CPU sets retarget a process's EXISTING threads, do NEW threads follow them,
and does a child process inherit them? Changes only this helper's own process default CPU set (and nothing of any
other process); the grandchild only reports where it runs.

    cpuset_probe.py --out result.json            (the experiment; run by run_campaign.py M7)
    cpuset_probe.py --role grandchild            (internal: prints its own default CPU sets and a run histogram)

Method (timeline of one helper process):
  1. thread T starts spinning and samples GetCurrentProcessorNumber() (phase "start": no default CPU set);
  2. SetProcessDefaultCpuSets(self, P-core ids)  -> phase "p_default" (T's samples after a 100 ms grace);
  3. SetProcessDefaultCpuSets(self, LP-E ids)    -> phase "e_default"; a NEW thread T2 starts and samples too, and a
     grandchild (this script, --role grandchild) is created and reports GetProcessDefaultCpuSets(itself) and where
     its own spinning thread ran.
  An existing thread is "retargeted" when its samples move into the P set after step 2 AND into the LP-E set after
  step 3 (>= 95 % of the post-grace samples); "not retargeted" when >= 20 % stay outside the new set in either phase;
  anything else is inconclusive (e.g. a loaded machine). Logical processor numbers are mapped to cores through
  GetSystemCpuSetInformation (EfficiencyClass: higher = more performant).

SDK declarations (Windows SDK 10.0.28000.0, third_party/winsdk/c/Include/10.0.28000.0):
  GetSystemCpuSetInformation, GetProcessDefaultCpuSets, SetProcessDefaultCpuSets  um/processthreadsapi.h:1275-1300
  SYSTEM_CPU_SET_INFORMATION (Size, Type, CpuSet.{Id, Group, LogicalProcessorIndex, CoreIndex, LastLevelCacheIndex,
    NumaNodeIndex, EfficiencyClass, AllFlags, Reserved/SchedulingClass, AllocationTag})  um/winnt.h:15279-15322
  GetCurrentProcessorNumber                                                       um/processthreadsapi.h:932
Walks the returned buffer by each entry's Size field (_Struct_size_bytes_(Size)).
"""
from __future__ import annotations

import argparse
import ctypes
import json
import struct
import subprocess
import sys
import threading
import time
from collections import Counter
from ctypes import wintypes
from pathlib import Path

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.GetSystemCpuSetInformation.argtypes = [ctypes.c_void_p, wintypes.ULONG, ctypes.POINTER(wintypes.ULONG),
                                           wintypes.HANDLE, wintypes.ULONG]
k32.GetSystemCpuSetInformation.restype = wintypes.BOOL
k32.SetProcessDefaultCpuSets.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.ULONG), wintypes.ULONG]
k32.SetProcessDefaultCpuSets.restype = wintypes.BOOL
k32.GetProcessDefaultCpuSets.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.ULONG), wintypes.ULONG,
                                         ctypes.POINTER(wintypes.ULONG)]
k32.GetProcessDefaultCpuSets.restype = wintypes.BOOL
k32.GetCurrentProcess.restype = wintypes.HANDLE
k32.GetCurrentProcessorNumber.restype = wintypes.DWORD

GRACE_S = 0.10
PHASE_S = 0.80


def cpu_sets() -> list[dict]:
    need = wintypes.ULONG(0)
    k32.GetSystemCpuSetInformation(None, 0, ctypes.byref(need), None, 0)
    buf = ctypes.create_string_buffer(need.value)
    if not k32.GetSystemCpuSetInformation(buf, need, ctypes.byref(need), None, 0):
        raise OSError(ctypes.get_last_error(), "GetSystemCpuSetInformation")
    raw = buf.raw[:need.value]
    out, off = [], 0
    while off + 8 <= len(raw):
        size, typ = struct.unpack_from("<II", raw, off)
        if size == 0:
            break
        if typ == 0 and off + 20 <= len(raw):  # CpuSetInformation
            cid, group, lp, core, llc, numa, eff, flags = struct.unpack_from("<IHBBBBBB", raw, off + 8)
            out.append({"id": cid, "group": group, "logical_processor": lp, "core": core, "llc": llc,
                        "efficiency_class": eff, "flags": flags})
        off += size
    return out


def default_sets(handle) -> list[int]:
    need = wintypes.ULONG(0)
    k32.GetProcessDefaultCpuSets(handle, None, 0, ctypes.byref(need))
    if need.value == 0:
        return []
    arr = (wintypes.ULONG * need.value)()
    if not k32.GetProcessDefaultCpuSets(handle, arr, need.value, ctypes.byref(need)):
        return [-1]
    return [int(x) for x in arr[:need.value]]


def set_default(ids: list[int]) -> tuple[bool, int]:
    """An empty list clears the default (CpuSetIds NULL, MS Learn SetProcessDefaultCpuSets)."""
    arr = (wintypes.ULONG * len(ids))(*ids) if ids else None
    ok = bool(k32.SetProcessDefaultCpuSets(k32.GetCurrentProcess(), arr, len(ids)))
    return ok, 0 if ok else ctypes.get_last_error()


class Sampler(threading.Thread):
    """Spins and counts GetCurrentProcessorNumber() per phase (ctypes releases the GIL during each call)."""

    def __init__(self, phase_ref: list[str]):
        super().__init__(daemon=True)
        self.phase_ref = phase_ref
        self.hist: dict[str, Counter] = {}
        self.running = True

    def run(self) -> None:
        get = k32.GetCurrentProcessorNumber
        while self.running:
            ph = self.phase_ref[0]
            self.hist.setdefault(ph, Counter())[int(get())] += 1


def share(hist: Counter, allowed: set[int]) -> float | None:
    total = sum(hist.values())
    return None if total == 0 else sum(c for lp, c in hist.items() if lp in allowed) / total


def grandchild() -> int:
    phase = ["run"]
    s = Sampler(phase)
    s.start()
    time.sleep(0.4)
    s.running = False
    s.join()
    print(json.dumps({"default_cpu_sets": default_sets(k32.GetCurrentProcess()),
                      "histogram": {str(k): v for k, v in sorted(s.hist.get("run", Counter()).items())}}))
    return 0


def experiment(out: Path) -> int:
    sets = [c for c in cpu_sets() if c["group"] == 0]
    classes = sorted({c["efficiency_class"] for c in sets})
    result: dict = {"method": "existing thread sampled before/after SetProcessDefaultCpuSets(P) then (LP-E); a new "
                              "thread and a grandchild created under the LP-E default (see cpuset_probe.py docstring)",
                    "cpu_sets": sets}
    if len(classes) < 2:
        result["verdicts"] = {"note": "one efficiency class only: not a hybrid CPU, nothing to test"}
        out.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        return 0
    p_ids = [c["id"] for c in sets if c["efficiency_class"] == classes[-1]]
    e_ids = [c["id"] for c in sets if c["efficiency_class"] == classes[0]]
    p_lps = {c["logical_processor"] for c in sets if c["efficiency_class"] == classes[-1]}
    e_lps = {c["logical_processor"] for c in sets if c["efficiency_class"] == classes[0]}
    result.update(p_cpu_set_ids=p_ids, e_cpu_set_ids=e_ids, p_logical=sorted(p_lps), e_logical=sorted(e_lps))

    phase = ["start"]
    t = Sampler(phase)
    t.start()
    time.sleep(0.4)
    calls = {}
    phase[0] = "p_grace"
    calls["set_p"] = set_default(p_ids)
    time.sleep(GRACE_S)
    phase[0] = "p_default"
    time.sleep(PHASE_S)
    phase[0] = "e_grace"
    calls["set_e"] = set_default(e_ids)
    time.sleep(GRACE_S)
    phase[0] = "e_default"
    t2_phase = ["new_thread"]
    t2 = Sampler(t2_phase)
    t2.start()
    readback = default_sets(k32.GetCurrentProcess())
    gc = subprocess.run([sys.executable, "-I", str(Path(__file__).resolve()), "--role", "grandchild"],
                        capture_output=True, text=True, timeout=60, check=False)
    time.sleep(PHASE_S)
    t.running = t2.running = False
    t.join()
    t2.join()
    try:
        gc_doc = json.loads(gc.stdout.strip().splitlines()[-1])
    except (ValueError, IndexError):
        gc_doc = {"error": f"grandchild exit {gc.returncode}"}
    set_default([])  # back to no default CPU set (this helper exits right after anyway)

    hist = {ph: {str(k): v for k, v in sorted(c.items())} for ph, c in t.hist.items()}
    p_share = share(t.hist.get("p_default", Counter()), p_lps)
    e_share = share(t.hist.get("e_default", Counter()), e_lps)
    new_share = share(t2.hist.get("new_thread", Counter()), e_lps)
    gc_hist = Counter({int(k): v for k, v in (gc_doc.get("histogram") or {}).items()})
    gc_share = share(gc_hist, e_lps)

    def verdict(*shares) -> str:
        if any(s is None for s in shares):
            return "inconclusive (no samples)"
        if all(s >= 0.95 for s in shares):
            return "yes"
        if any(s <= 0.80 for s in shares):
            return "no"
        return "inconclusive"

    gc_sets = gc_doc.get("default_cpu_sets")
    result.update({
        "calls": {k: {"ok": v[0], "win32_error": v[1]} for k, v in calls.items()},
        "readback_default_cpu_sets": readback, "existing_thread_histogram": hist,
        "new_thread_histogram": {str(k): v for k, v in sorted(t2.hist.get("new_thread", Counter()).items())},
        "grandchild": gc_doc,
        "shares": {"existing_in_p_after_p_default": p_share, "existing_in_e_after_e_default": e_share,
                   "new_thread_in_e": new_share, "grandchild_in_e": gc_share},
        "verdicts": {
            "existing_threads_retargeted": verdict(p_share, e_share),
            "new_threads_follow_default": verdict(new_share),
            "child_inherits_default_setting": ("yes" if gc_sets and sorted(gc_sets) == sorted(e_ids) else
                                               "no" if gc_sets == [] else f"unclear ({gc_sets})"),
            "child_runs_on_parent_default_cores": verdict(gc_share)}})
    out.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path)
    ap.add_argument("--role", choices=["experiment", "grandchild"], default="experiment")
    a = ap.parse_args(argv)
    if a.role == "grandchild":
        return grandchild()
    if not a.out:
        ap.error("--out is required")
    return experiment(a.out)


if __name__ == "__main__":
    sys.exit(main())
