"""Read-only Windows queries through ctypes (no handle on any process the campaign did not start).

Every declaration below was checked against the Windows SDK 10.0.28000.0 headers used by the build
(third_party/winsdk/c/Include/10.0.28000.0):
  * GetSystemPowerStatus, SYSTEM_POWER_STATUS          um/winbase.h:8295-8309
  * CreateToolhelp32Snapshot, Process32FirstW/NextW,
    PROCESSENTRY32W, TH32CS_SNAPPROCESS (0x2)          um/TlHelp32.h:34-37, 54, 142-170
  * GetProcessTimes, GetSystemTimes                    um/processthreadsapi.h:139-145, 1026-1030
  * QueryPerformanceFrequency                          um/profileapi.h:41-43
  * GlobalMemoryStatusEx, MEMORYSTATUSEX               um/sysinfoapi.h:66-76
  * OpenProcess, PROCESS_QUERY_LIMITED_INFORMATION     um/winnt.h:13886 (0x1000)
Toolhelp snapshots read the process list without opening any process. OpenProcess is used only on the campaign's own
children (to read their CPU time after they exit).
On a non-Windows host every function returns None, so the pure-Python parts stay testable.
"""
from __future__ import annotations

import ctypes
import os
import sys
from ctypes import wintypes

IS_WINDOWS = sys.platform == "win32"
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
TH32CS_SNAPPROCESS = 0x00000002
MAX_PATH = 260
_INVALID_HANDLE = ctypes.c_void_p(-1).value

class SYSTEM_POWER_STATUS(ctypes.Structure):
    _fields_ = [("ACLineStatus", wintypes.BYTE), ("BatteryFlag", wintypes.BYTE),
                ("BatteryLifePercent", wintypes.BYTE), ("SystemStatusFlag", wintypes.BYTE),
                ("BatteryLifeTime", wintypes.DWORD), ("BatteryFullLifeTime", wintypes.DWORD)]


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ProcessID", wintypes.DWORD),
                ("th32DefaultHeapID", ctypes.c_size_t), ("th32ModuleID", wintypes.DWORD),
                ("cntThreads", wintypes.DWORD), ("th32ParentProcessID", wintypes.DWORD),
                ("pcPriClassBase", wintypes.LONG), ("dwFlags", wintypes.DWORD),
                ("szExeFile", wintypes.WCHAR * MAX_PATH)]


class MEMORYSTATUSEX(ctypes.Structure):
    _fields_ = [("dwLength", wintypes.DWORD), ("dwMemoryLoad", wintypes.DWORD),
                ("ullTotalPhys", ctypes.c_ulonglong), ("ullAvailPhys", ctypes.c_ulonglong),
                ("ullTotalPageFile", ctypes.c_ulonglong), ("ullAvailPageFile", ctypes.c_ulonglong),
                ("ullTotalVirtual", ctypes.c_ulonglong), ("ullAvailVirtual", ctypes.c_ulonglong),
                ("ullAvailExtendedVirtual", ctypes.c_ulonglong)]


if IS_WINDOWS:
    _k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    # Full prototypes: without them ctypes passes Python ints as 32-bit C ints (handles are pointer-sized).
    _k32.GetSystemPowerStatus.argtypes = [ctypes.POINTER(SYSTEM_POWER_STATUS)]
    _k32.GetSystemPowerStatus.restype = wintypes.BOOL
    _k32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    _k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    _k32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    _k32.Process32FirstW.restype = wintypes.BOOL
    _k32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    _k32.Process32NextW.restype = wintypes.BOOL
    _k32.CloseHandle.argtypes = [wintypes.HANDLE]
    _k32.CloseHandle.restype = wintypes.BOOL
    _k32.GetSystemTimes.argtypes = [ctypes.POINTER(wintypes.FILETIME)] * 3
    _k32.GetSystemTimes.restype = wintypes.BOOL
    _k32.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
    _k32.GetProcessTimes.restype = wintypes.BOOL
    _k32.QueryPerformanceFrequency.argtypes = [ctypes.POINTER(ctypes.c_longlong)]
    _k32.QueryPerformanceFrequency.restype = wintypes.BOOL
    _k32.GlobalMemoryStatusEx.argtypes = [ctypes.POINTER(MEMORYSTATUSEX)]
    _k32.GlobalMemoryStatusEx.restype = wintypes.BOOL
    _k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    _k32.OpenProcess.restype = wintypes.HANDLE


def _filetime_100ns(ft: wintypes.FILETIME) -> int:
    return (ft.dwHighDateTime << 32) | ft.dwLowDateTime


def power_status() -> dict | None:
    """GetSystemPowerStatus: ACLineStatus 0 = offline, 1 = online, 255 = unknown; SystemStatusFlag 1 = battery saver
    on (MS Learn, SYSTEM_POWER_STATUS)."""
    if not IS_WINDOWS:
        return None
    s = SYSTEM_POWER_STATUS()
    if not _k32.GetSystemPowerStatus(ctypes.byref(s)):
        return {"error": ctypes.get_last_error()}
    ac = {0: False, 1: True}.get(s.ACLineStatus)
    return {"ac_line_status": int(s.ACLineStatus), "ac_online": ac, "battery_saver_on": s.SystemStatusFlag == 1,
            "battery_percent": None if s.BatteryLifePercent == 255 else int(s.BatteryLifePercent)}


def process_list() -> list[dict] | None:
    """Image name, pid and parent pid of every process (Toolhelp32 snapshot; nothing is opened)."""
    if not IS_WINDOWS:
        return None
    snap = _k32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if not snap or snap == _INVALID_HANDLE:
        return None
    out: list[dict] = []
    try:
        e = PROCESSENTRY32W()
        e.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        ok = _k32.Process32FirstW(snap, ctypes.byref(e))
        while ok:
            out.append({"name": e.szExeFile, "pid": int(e.th32ProcessID), "ppid": int(e.th32ParentProcessID)})
            ok = _k32.Process32NextW(snap, ctypes.byref(e))
    finally:
        _k32.CloseHandle(snap)
    return out


def system_times() -> tuple[int, int, int] | None:
    """(idle, kernel, user) in 100 ns units; kernel time includes idle time (MS Learn, GetSystemTimes)."""
    if not IS_WINDOWS:
        return None
    idle, kernel, user = wintypes.FILETIME(), wintypes.FILETIME(), wintypes.FILETIME()
    if not _k32.GetSystemTimes(ctypes.byref(idle), ctypes.byref(kernel), ctypes.byref(user)):
        return None
    return _filetime_100ns(idle), _filetime_100ns(kernel), _filetime_100ns(user)


def busy_fraction(t0: tuple[int, int, int] | None, t1: tuple[int, int, int] | None) -> float | None:
    """System-wide CPU busy fraction between two system_times() readings."""
    if not t0 or not t1:
        return None
    idle = t1[0] - t0[0]
    total = (t1[1] - t0[1]) + (t1[2] - t0[2])
    if total <= 0:
        return None
    return max(0.0, min(1.0, (total - idle) / total))


def qpc_frequency() -> int | None:
    if not IS_WINDOWS:
        return None
    f = ctypes.c_longlong(0)
    if not _k32.QueryPerformanceFrequency(ctypes.byref(f)) or f.value <= 0:
        return None
    return int(f.value)


def memory_status() -> dict | None:
    if not IS_WINDOWS:
        return None
    m = MEMORYSTATUSEX()
    m.dwLength = ctypes.sizeof(MEMORYSTATUSEX)
    if not _k32.GlobalMemoryStatusEx(ctypes.byref(m)):
        return None
    return {"memory_load_pct": int(m.dwMemoryLoad), "total_mb": m.ullTotalPhys // (1 << 20),
            "available_mb": m.ullAvailPhys // (1 << 20)}


class ChildCpu:
    """CPU time of one of the campaign's own child processes: a query handle opened while it runs (so the process
    object outlives its exit), read after it exits."""

    def __init__(self, pid: int):
        self.handle = None
        if IS_WINDOWS:
            h = _k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
            self.handle = h or None

    def seconds(self) -> float | None:
        if not self.handle:
            return None
        c, e, k, u = wintypes.FILETIME(), wintypes.FILETIME(), wintypes.FILETIME(), wintypes.FILETIME()
        if not _k32.GetProcessTimes(self.handle, ctypes.byref(c), ctypes.byref(e), ctypes.byref(k),
                                    ctypes.byref(u)):
            return None
        return (_filetime_100ns(k) + _filetime_100ns(u)) / 1e7

    def close(self) -> None:
        if self.handle:
            _k32.CloseHandle(self.handle)
            self.handle = None


def username() -> str:
    return os.environ.get("USERNAME", "")
