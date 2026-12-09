# Dependency & supply-chain audit

Policy: official vendor channels only; every artifact pinned, digest-verified against the
publisher's registry, Authenticode-checked (PE files), Windows-Defender-scanned, recorded in
`config/deps.lock.json`. Third-party source: quarantine → static audit (`security/audit_repo.py`)
→ promote. Nothing from a third-party tree is ever built or executed before promotion.

## 1. Binary/SDK dependencies (`tools/fetch_deps.py`, verified 2026-12-09)

| Artifact | Version | Channel | Digest check | Authenticode (PE files) | Defender |
|---|---|---|---|---|---|
| Microsoft.Windows.SDK.CPP | 10.0.28000.3231 | api.nuget.org | NuGet catalog SHA-512 ✔ | 278/278 Valid — Microsoft Corporation | clean |
| Microsoft.Windows.SDK.CPP.x64 | 10.0.28000.3231 | api.nuget.org | NuGet catalog SHA-512 ✔ | (import libs only, no PE) | clean |
| Microsoft.Direct3D.D3D12 (Agility) | 1.621.0 | api.nuget.org | NuGet catalog SHA-512 ✔ | 15/15 Valid — Microsoft | clean |
| Microsoft.Direct3D.DXC | 1.10.2611.19 | api.nuget.org | NuGet catalog SHA-512 ✔ | 12/12 Valid — Microsoft | clean |
| Microsoft.Direct3D.DirectStorage | 1.4.0 | api.nuget.org | NuGet catalog SHA-512 ✔ | 6/6 Valid — Microsoft | clean |
| WinPixEventRuntime | 1.0.240308001 | api.nuget.org | NuGet catalog SHA-512 ✔ | 4/4 Valid — Microsoft | clean |
| Intel XeSS SDK | 3.0.2 (`XeSS_SDK_3.0.2.zip`) | github.com/intel/xess release | GitHub asset sha256 digest ✔ | 4 runtime DLLs Valid — Intel Corporation; **5 sample `.exe` unsigned → never executed** | clean |
| Zydis (+Zycore submodule) | v4.1.1 @ `a2278f1d254e` | github.com/zyantific/zydis tag | git tag + commit recorded | n/a (built from source) | clean |
| CMake / Ninja | 4.5.1 / 1.13.2 | PyPI (scikit-build, Kitware) into `.venv` | pip hash-checked wheels | — | — |
| MSVC STL/CRT headers (reference copy) | 14.51.36244 `CRT.Headers.base` | Microsoft VS 18 channel manifest | SHA-256 from signed manifest ✔ | — | — |

## 2. Toolchain integrity incident — 2026-12-09

* **Finding:** installed `VC\Tools\MSVC\14.51.36231\include\__msvc_doom_core.hpp` (the STL's fatal-
  error "doom function" header, included unconditionally by `<yvals.h>` and `<utility>`) contains
  2,756 bytes at 7.94 bits/byte entropy — the **same length** as the genuine header but scrambled
  in place (not a repeating-key XOR). Every C++ compile on this machine failed.
* **Scope check:** `tools/security/toolchain_integrity.py` compared all installed STL/CRT headers
  with Microsoft's official `Microsoft.VC.14.51.CRT.Headers.base` (14.51.36244, SHA-256 verified
  against the VS channel manifest): **302 identical, 0 text differences, 1 corrupt**. All 73
  compiler binaries in `bin\Hostx64\x64` are **Authenticode-valid** (Microsoft). Defender scan of the
  include tree: no threats. Cause unknown (corruption vs. tampering cannot be distinguished from
  here; same-length uniform-entropy replacement is not typical of disk corruption).
* **Mitigation (project-local, reversible):** official copy of the single file in
  `build/toolchain_overlay/msvc_include/`, prepended to `INCLUDE` by `tools/devenv.py`, which
  prints a warning on every use. **The Visual Studio installation was not modified.**
* **Recommended owner actions:** Visual Studio Installer → Repair; Windows Defender full scan;
  then re-run `toolchain_integrity.py` and delete `build/toolchain_overlay/`.

## 3. Repository verdicts (metadata audit via GitHub API — see `docs/KNOWLEDGE_INDEX.md` §4)

* **Rejected — suspicious/tainted:** `Snatukins/victory-render-lab`, `MRSEEO/VIctory-Intel-Arc`
  (non-fork copies of Take-Two-DMCA-disabled GTA VI port code; `-ExecutionPolicy Bypass` launchers;
  one owner named "EAC Bypasser 123").
* **Rejected — nonexistent (LLM-fabricated):** `nullbrik/RageForge`, `Sahilg93/arm64-recompiler`.
* **Rejected — irrelevant:** `heydemoura/PS5_Longshot`, `supernovae/intel-arc-inference-lab`.
* **Reference-by-URL only (GPL / unlicensed / EULA):** `KytyPS5/KytyPS5`, `boykopovar/AnyPS5`
  (both ship auto-updaters/prebuilt binaries; GPL), `shadps4-emu/shadPS4`, `dexyfex/CodeWalker`
  (no license), `microsoft/GDK` (EULA binds on download, bans RE).
* **Cloned (permissive / docs), quarantined pending static audit:** see §4.

## 4. Quarantined reference clones — static audit results

`security/audit_repo.py audit <name> --defender` on all 24 shallow clones (2026-12-09). Full
reports: `security/audit_reports/<name>.json`; append-only log: `security/DEPENDENCY_AUDIT_LOG.jsonl`.
**Policy decision:** none of these is a build dependency, so all stay in `third_party/_quarantine/`
as *read-only references* (reading from quarantine is allowed; building/executing is not). A repo is
promoted (`audit_repo.py promote`, which also neutralizes agent-instruction files) only when it
becomes a build input. GPL repos are ideas-only (`docs/SCOPE_AND_LEGAL.md`).

| Repo | HEAD | Verdict | HIGH/MED/LOW | Defender | Notes |
|---|---|---|---|---|---|
| `Cxbx-Reloaded__Cxbx-Reloaded-legacy` |  | BLOCK | 6/19/0 | clean | HIGH = prebuilt executables in tree; never executed. GPL-2.0 → read-only reference. |
| `Cxbx-Reloaded__XbSymbolDatabase` |  | REVIEW | 0/1/0 | clean |  |
| `Force67__prosperity` |  | REVIEW | 0/27/0 | clean |  |
| `GPUOpen-LibrariesAndSDKs__D3D12MemoryAllocator` |  | BLOCK | 1/2/0 | clean | HIGH = sample binary `bin/D3D12Sample.exe`; never executed. MIT; `AGENTS.md` present. |
| `GPUOpen-Tools__isa_spec_manager` |  | PASS | 0/0/0 | clean |  |
| `GameTechDev__PresentMon` |  | BLOCK | 2/19/0 | clean | HIGH = vendored tool binaries (`Tools/PresentBench.exe`, `Tools/awk.exe`); never executed. MIT source; `AGENTS.md` present (untrusted data). |
| `KytyPS5__KytyPS5` |  | BLOCK | 1/15/0 | clean | HIGH = one prebuilt executable in tree; never executed. GPL-2.0 → read-only reference; auto-updater never built/run. |
| `N64Recomp__N64Recomp` |  | PASS | 0/0/0 | clean |  |
| `WinDurango__WinDurango` |  | REVIEW | 0/11/0 | clean |  |
| `boykopovar__AnyPS5` |  | REVIEW | 0/104/67 | clean |  |
| `hedge-dev__XenonRecomp` |  | PASS | 0/0/0 | clean |  |
| `hedge-dev__XenosRecomp` |  | PASS | 0/0/0 | clean |  |
| `intelxed__xed` |  | PASS | 0/0/1 | clean |  |
| `lifting-bits__remill` |  | REVIEW | 0/13/0 | clean | `CLAUDE.md` present in repo root (untrusted data, never instructions). |
| `microsoft__D3D12TranslationLayer` |  | REVIEW | 0/1/0 | clean |  |
| `microsoft__Detours` |  | REVIEW | 0/10/0 | clean |  |
| `microsoft__DirectStorage` |  | REVIEW | 0/5/0 | clean |  |
| `microsoft__DirectX-Headers` |  | REVIEW | 0/1/0 | clean |  |
| `microsoft__DirectX-Specs` |  | REVIEW | 0/4/0 | clean |  |
| `microsoft__hlsl-specs` |  | REVIEW | 0/2/0 | clean |  |
| `sammwyy__xvalkyrie` |  | REVIEW | 0/9/0 | clean |  |
| `sawickiap__D3d12info` |  | BLOCK | 5/0/0 | clean | HIGH = vendored Agility SDK DLLs / tools; never executed. MIT. |
| `shadps4-emu__shadPS4` |  | REVIEW | 0/13/1 | clean |  |
| `sharpemu__sharpemu` |  | BLOCK | 1/5/11 | clean | HIGH `ps_encoded_command` reviewed by hand: `tests/SharpEmu.Libs.Tests/Cpu/WindowsCrashCaptureTests.cs:97` base64-encodes a locally built probe script (`BuildProbe`) to spawn a crash target for its crash-capture test — benign test harness, no payload. |

Verdict legend: BLOCK = has HIGH findings (here: prebuilt binaries in tree, or one reviewed false
positive) → never promoted without a written justification; REVIEW = MEDIUM only (typically
build-time downloads, CI scripts, agent-instruction files); PASS = no findings above LOW.
