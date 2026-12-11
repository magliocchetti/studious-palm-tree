# Dependency & supply-chain audit

Policy: official vendor channels only; every artifact pinned, digest-verified against the
publisher's registry, Authenticode-checked (PE files), Windows-Defender-scanned, recorded in
`config/deps.lock.json`. Third-party source: quarantine → static audit (`security/audit_repo.py`)
→ promote. Nothing from a third-party tree is ever built or executed before promotion.

## 0. State at parking (2026-12-11)

The sections below are a dated record and are kept as written; this summary gives the current state.

* **Fetched dependencies** (§1): unchanged since 2026-12-09; the lock is `config/deps.lock.json`.
* **Promoted source trees** (build inputs, §5.5): `third_party/GameTechDev__PresentMon` at v2.6.1
  `95d0312a` and `third_party/GPUOpen-Tools__isa_spec_manager` at `72073654`. Checked 2026-12-11:
  both HEADs match the audited commits; `git status` in the PresentMon tree shows only the two
  `Tools/*.exe` deleted under OA-1 and `AGENTS.md` renamed at promotion, and the isa_spec_manager
  tree is clean. `pm_subset_lock.py --check`: 58 files match.
* **Quarantine** (§4): 23 reference clones, read-only, never built.
* **Toolchain incident** (§2): resolved 2026-12-10 (303 identical, 0 corrupt, overlay retired). Still
  recommended as precautions: a Defender full scan and Windows Memory Diagnostic (owner).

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
| AMD machine-readable GPU ISA XML | `AMD_GPU_MR_ISA_XML_2026_08_06.zip` | gpuopen.com | trust-on-first-use sha256 pin (AMD publishes no digest; §5.4) | no PE files | clean |
| CMake / Ninja | 4.5.1 / 1.13.2 | PyPI (scikit-build, Kitware) into `.venv` | pip hash-checked wheels | — | — |
| pytest (+ colorama, iniconfig, packaging, pluggy, Pygments) | 9.2.0 | PyPI into `.venv` (test runner only) | install not recorded *(unverified)* | — | — |
| MSVC STL/CRT headers (reference copy) | 14.51.36244 `CRT.Headers.base` | Microsoft VS 18 channel manifest | SHA-256 from signed manifest ✔ | — | — |

The AMD and pytest rows were added on 2026-12-11 (from §5.4 and `pip list`); the rest is the
2026-12-09 record.

The Authenticode step (`authenticode_report`) fails closed: the artifact is rejected when PowerShell
cannot start, exits non-zero, or prints a line without a status and a path. The directory reaches
PowerShell through an environment variable, so no character in a path can change how the script
parses, and Windows PowerShell starts without an inherited `PSModulePath`. With a PowerShell 7 module
path inherited from the calling shell, Windows PowerShell could not load `Get-AuthenticodeSignature`
and printed an empty status for every file (observed 2026-12-11 on a copy of a system DLL in a scratch
directory). The table's statuses and signer names come from working signature checks.

## 2. Toolchain integrity incident — 2026-12-09

**Status: resolved 2026-12-10** (see *Resolution* at the end of this section). Re-checked
2026-12-11: `security/TOOLCHAIN_INTEGRITY.json` records 303 identical headers and 0 corrupt ones,
`build/toolchain_overlay/msvc_include/` does not exist, and `devenv.py --print` reports no overlay.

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
* **Resolution (2026-12-10, by the owner):** three Visual Studio repairs each failed before reaching
  the C++ packages ("Skipping Repair … since the package or a parent package had a vital failure").
  Attempt 1: the cached payload `Microsoft.Net.10.0.Runtime/aspnetcore-runtime-x64.zip` was corrupt
  (SHA-256 mismatch against its `_package.json`; a read-only check of the whole package cache found
  350 payloads intact and only this one corrupt; the SSD reports Healthy). The owner deleted that
  cache folder, and the re-download verified. Attempts 2–3: the installer itself throws
  `System.OverflowException` while parsing the streamed `Microsoft.VisualStudio.TestTools.TestPlatform.IDE`
  VSIX (in `System.IO.Packaging` ZIP64 extra-field parsing) — reproducible, so most likely an installer
  issue on this Insider build rather than corruption; it blocks repairs/updates of dependent packages
  until fixed upstream or that component is removed. The owner then copied the SHA-256-verified official
  header (from `Microsoft.VC.14.51.CRT.Headers.base` 14.51.36244) over the corrupt file. Re-check:
  **303 identical, 0 corrupt**; the overlay is gone and `devenv.py` no longer warns. Two same-size
  content changes in Visual Studio files remain unexplained: a Defender full scan and Windows Memory
  Diagnostic are recommended as precautions.

## 3. Repository verdicts (metadata audit via GitHub API — see `docs/KNOWLEDGE_INDEX.md` §4)

* **Rejected — suspicious/tainted:** `Snatukins/victory-render-lab`, `MRSEEO/VIctory-Intel-Arc`
  (non-fork copies of Take-Two-DMCA-disabled GTA VI port code; `-ExecutionPolicy Bypass` launchers;
  one owner named "EAC Bypasser 123").
* **Rejected — nonexistent (LLM-fabricated):** `nullbrik/RageForge`, `Sahilg93/arm64-recompiler`.
* **Rejected — irrelevant:** `heydemoura/PS5_Longshot`, `supernovae/intel-arc-inference-lab`.
* **Reference-by-URL only (GPL / unlicensed / EULA):** `KytyPS5/KytyPS5`, `boykopovar/AnyPS5`
  (both ship auto-updaters/prebuilt binaries; GPL), `shadps4-emu/shadPS4`, `dexyfex/CodeWalker`
  (no license), `microsoft/GDK` (EULA binds on download, bans RE).
* **Cloned (permissive / docs) into quarantine and statically audited:** see §4.

## 4. Quarantined reference clones — static audit results

`security/audit_repo.py audit <name> --defender` on all 24 shallow clones (2026-12-09). Full
reports: `security/audit_reports/<name>.json`; append-only log: `security/DEPENDENCY_AUDIT_LOG.jsonl`.
**Policy decision:** a repo stays in `third_party/_quarantine/` as a *read-only reference* (reading
from quarantine is allowed; building/executing is not) until it becomes a build input; only then is
it promoted (`audit_repo.py promote`, which also neutralizes agent-instruction files). On 2026-12-09
none was a build input. Since then two have been promoted: PresentMon v2.6.1 (a fresh clone of the
release tag; the original dev clone stays in quarantine) and isa_spec_manager (§5.5). GPL repos are
ideas-only (`docs/SCOPE_AND_LEGAL.md`).

| Repo | HEAD | Verdict | HIGH/MED/LOW | Defender | Notes |
|---|---|---|---|---|---|
| `Cxbx-Reloaded__Cxbx-Reloaded-legacy` |  | BLOCK | 6/19/0 | clean | HIGH = prebuilt executables in tree; never executed. GPL-2.0 → read-only reference. |
| `Cxbx-Reloaded__XbSymbolDatabase` |  | REVIEW | 0/1/0 | clean |  |
| `Force67__prosperity` |  | REVIEW | 0/27/0 | clean |  |
| `GPUOpen-LibrariesAndSDKs__D3D12MemoryAllocator` |  | BLOCK | 1/2/0 | clean | HIGH = sample binary `bin/D3D12Sample.exe`; never executed. MIT; `AGENTS.md` present. |
| `GPUOpen-Tools__isa_spec_manager` | `720736542c71` | PASS | 0/0/0 | clean | Re-audited 2026-12-09 (Phase 1 wave 0), tree digest unchanged; **promoted** 2026-12-10 (test-only oracle), see §5.5. |
| `GameTechDev__PresentMon` | `95d0312ab564` (tag v2.6.1) | REVIEW | 0/11/1 | clean | Phase 1 pin (OA-2). First audit BLOCK 2/11/1 (the two `Tools/*.exe`); both deleted under OA-1, re-audit 0 HIGH. **Promoted** 2026-12-09 (wave-0 integration), see §5.5. |
| `GameTechDev__PresentMon__dev-02aa0982` | `02aa0982` (unreleased 2.7.0-dev) | BLOCK | 2/19/0 | clean | The original clone, renamed 2026-12-09 (tree digest `dbb98eb5…` re-verified after the move). Read-only reference for line numbers cited by the Phase 1 research; never built or promoted. Its audit record is the 2026-12-09 log entry with that digest. |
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

## 5. Phase 1 vendor intake (wave 0, 2026-12-09)

### 5.0 Owner approvals (given 2026-12-09 in reply to the Phase 1 gate questions)

> * OA-2 = pin PresentMon to the official **v2.6.1 release tag**.
> * OA-1 = **delete the 2 unused prebuilt binaries** (Tools/PresentBench.exe, Tools/awk.exe),
>   re-audit to 0 HIGH, then promote normally. This approval covers ONLY those two files.
> * OA-3 = **approve the trust-on-first-use fetch** of AMD_GPU_MR_ISA_XML_2026_08_06.zip from
>   gpuopen.com through tools/fetch_deps.py (pin sha256 on first fetch, Defender scan, read the
>   licence before any use, record a documented exception).

### 5.1 PresentMon — pinned to release v2.6.1

* **Pin:** tag `v2.6.1` → commit `95d0312ab564d89f4b98278a3501ba347259f6cb` (lightweight tag;
  `git ls-remote --tags https://github.com/GameTechDev/PresentMon.git`, and `rev-parse HEAD` of the
  clone agree). GitHub release `v2.6.1`: not a draft, not a pre-release, published 2026-12-04, target
  `main`. Commit date 2026-11-03. This is a **released** version, unlike the earlier dev clone.
* **Clone:** `third_party/_quarantine/GameTechDev__PresentMon`, with the hardened procedure of
  `build/clone_refs.sh` (`GIT_LFS_SKIP_SMUDGE=1 GIT_TERMINAL_PROMPT=0`, `-c core.hooksPath=NUL
  -c submodule.recurse=false clone --depth 1 --no-recurse-submodules`) plus `--branch v2.6.1`.
  No `.gitmodules`; only git's `*.sample` hooks.
* **Audit 1** (`audit_repo.py audit GameTechDev__PresentMon --defender`): BLOCK, HIGH 2 / MEDIUM 11 /
  LOW 1, Defender clean. The only HIGH findings were the two files OA-1 covers:

  | Deleted under OA-1 | Size | sha256 |
  |---|---|---|
  | `Tools/PresentBench.exe` | 49,152 | `4a083afb6a305ef03e1a66d2b66c588513ca481125ebcd3b04d9321282d9008a` |
  | `Tools/awk.exe` | 352,768 | `d97fb11ee1d2f13b9661f180a680b3edc43882c9a998222a8e579129d838138d` |

  Neither is under `PresentData/`, `IntelPresentMon/CommonUtilities/`, `Provider/` or `Tests/Gold`.
* **Audit 2** (after the deletion): **REVIEW, HIGH 0** / MEDIUM 11 / LOW 1, 1,014 files, Defender
  clean, tree digest `5420bd7833fe73c3cf0977af6398c06745a932cf4c0eab404ec3b3dba090a208`.
* **MEDIUM review** (all are developer tooling Phase 1 never runs; nothing from this tree is built
  with its own MSBuild/PowerShell scripts):
  * `AGENTS.md` — agent-instruction file: untrusted data, never instructions; renamed on promotion.
  * `IntelPresentMon/AppCef/Batch/cef-lock.psm1:178` — downloads the CEF archive for the GUI app.
  * `IntelPresentMon/KernelProcess/KernelProcess.vcxproj:113` — post-build SignTool with an internal
    test certificate; `PresentMonService.vcxproj:83,110` — pre-build `build-scripts\pre-build.bat`;
    `PresentMon.props:16` — pre-build `Tools\generate_version_header.cmd`.
  * `IntelPresentMon/docs/IntelPresentMonSequence.vsdx` — Visio document (ZIP container).
  * `Tests/pull-aux.ps1:102,164`, `Tests/push-aux.ps1:228,234` — pull/push of the optional
    auxiliary test data (GitHub releases of `planetchili/IPMAuxTestData`). Phase 1 uses only the
    in-tree `Tests/Gold` (6 ETLs + CSVs).
  * LOW: `IntelPresentMon/AppCef/CefNano.args.json:97` — a `127.0.0.1` debug origin.
* **Licences:** `LICENSE.txt:1-19` MIT (Copyright (C) 2017-2024 Intel Corporation); `THIRD_PARTY.txt`
  lists the vendored third-party notices (ADL MIT, NVAPI, ...). **`IntelPresentMon/ControlLib/igcl/
  igcl_api.h:1-9` is Intel-proprietary** ("Intel copyrighted materials ... governed by the express
  license under which they were provided"), identical lines in v2.6.1 and the dev tree. The other
  files in that directory (`cApiWrapper.cpp`, `IgclControlLibCompatibility.*`,
  `IgclTelemetryProvider.*`) are MIT. vi_telemetry uses only that header, only on Intel hardware,
  and it is never committed (`third_party/` is git-ignored).
* **Subset Phase 1 uses:** `PresentData/` (the 8 TUs of `PresentData/PresentData.vcxproj:372-379`:
  Debug, GpuTrace, InterPresentActivity, NvidiaTraceConsumer, PresentMonTraceConsumer,
  TraceConsumer, PresentMonTraceSession, TraceLogging) and `PresentData/ETW/`;
  `IntelPresentMon/CommonUtilities/mc/` plus the small headers (Hash, Meta, SampleStatistics, Qpc,
  Math, cnr/FixedVector, win/WinAPI, log/Log, Exception, str/String, PrecisionWaiter); `Provider/`;
  `Tests/Gold`.
* **Status:** audited to 0 HIGH; **promoted** to `third_party/GameTechDev__PresentMon` in the wave-0
  integration (2026-12-09) — see §5.5.

### 5.2 PresentMon v2.6.1 vs the dev clone 02aa0982 (capture subset)

The Phase 1 research and design cite line numbers from dev `02aa0982`. Over the subset above
(90 files in v2.6.1, 95 in dev; this count takes only `Provider/PresentMonProvider.h` from
`Provider/`): **67 identical, 23 changed, 5 only in dev, 0 only in v2.6.1.** Counting every file of
`Provider/`, `PresentData/`, `mc/`, the small headers and `Tests/Gold/` (review re-count 2026-12-09):
102 in v2.6.1, 108 in dev, 6 only in dev, 0 only in v2.6.1.
`Tests/Gold/*` (24 files) and `Tests/GoldEtlCsvTests.cpp` are byte-identical.

* Only in dev: `PresentData/CMakeLists.txt` (v2.6.1 has only the `.vcxproj`; same 8 TUs),
  `Provider/CMakeLists.txt` (v2.6.1 has only `Provider.vcxproj`), `mc/AnimationErrorTracker.{h,cpp}`,
  `mc/DisplayFrameQueue.{h,cpp}`. Neither upstream CMakeLists exists in v2.6.1: the design's
  `vi_pm_presentdata` ("the 8 TUs from PresentData/CMakeLists.txt:1-60", in the `capture` component
  of `docs/PHASE1_DESIGN.md`) takes the same 8 TUs from `PresentData/PresentData.vcxproj:372-379`
  instead.
* `win/WinAPI.h` (-4 lines): dev guards `WIN32_LEAN_AND_MEAN`/`NOMINMAX` with `#ifndef`; v2.6.1
  defines them unconditionally. Line 4 (`#define _WIN32_WINNT 0x0603`) is the same in both.
* `PresentData/PresentMonTraceConsumer.{hpp,cpp}` (+3/-12, +32/-175): dev adds `IsEndRundown`,
  `WaitForSyncDPC`, `PresentFrameType`, a reworked FrameId deferral and `IsStaleAppTimingData`.
  The `mTrack*` flags are at v2.6.1 `:332-343` (dev `:340-351`), the `GPUDuration` comment at
  `:182-183` (dev `:183-184`), `DequeueProcessEvents` at `:372` and `GetNumOverflowedPresents` at
  `:374` (dev `:382`). `mTrackD3D12ShaderCompilation` exists in both.
* `PresentData/GpuTrace.{hpp,cpp}` (+3/-11, +74/-139): dev adds HwQueue packet retirement and
  timestamps on context register/unregister; `ETW/Microsoft_Windows_DxgKrnl.h` `HwQueue_Stop` and
  its keyword patch exist only in dev.
* `PresentData/PresentMonTraceSession.cpp` (+33/-108): dev adds ETW provider-control debug logging
  and the `HwQueue_Stop` patch. `PresentMonTraceSession.hpp:71` and `Debug.hpp:5` are unchanged.
* `AMD_FSR_FG = 101` frame type (`ETW/Intel_PresentMon.h`, `PresentEventEnums.hpp`, `Debug.cpp`)
  exists only in dev. Small behavioural differences: `InterPresentActivity.cpp` (v2.6.1 warns on a
  double close), `NvidiaTraceConsumer.cpp` (dev replaces a stale flip request).
* `mc/*` (MetricsCalculator*, SwapChainState, UnifiedSwapChain, MetricsTypes, FrameMetricsMemberMap):
  dev refactors the frame-generation pipeline (`ProcessPresent`, `ReadyDisplayRow`,
  `AnimationDisplayContext`, SIMULATION_FPS / SIMULATION_FRAME_TIME metrics); v2.6.1 has the
  older `UnifiedSwapChain::Enqueue(FrameData&&, MetricsVersion)` + `ReadyItem` API and
  `ComputeMetricsForPresent(..., MetricsVersion)`. `FrameMetricsMemberMap.h:6` is unchanged.
* Outside the subset but cited: `Tests/PresentMon.cpp` — the gold-CSV flag derivation is at v2.6.1
  `:247-279` (dev `:250-288`); v2.6.1 does **not** add `--track_pc_latency` for V2 CSVs and always
  adds `--qpc_time_ms` for time-format case 2 (dev checks the CPUStartQPCTimeInMs column).
  `igcl_api.h` is 451 lines shorter in v2.6.1 (both `CTL_IMPL` 1.1); the cited power/thermal-limit
  block is at `:6508-6522` (dev `:6731-6745`), same content. `IgclControlLibCompatibility.cpp` and
  `Provider/PresentMonProvider.h:21-23` are identical.

### 5.3 isa_spec_manager

* HEAD `720736542c7177de7e7970dec53d6a4a72cfef52`, MIT (`LICENSE`, Copyright (c) 2026 Advanced
  Micro Devices). Re-audited 2026-12-09 with Defender: PASS 0/0/0, 89 files, tree digest
  `ddea28898fdfc684f68227fd966a492065b6358f836c81441ed314a430641f6d` (unchanged).
* Bundles **tinyxml2 8.0.0** (`source/third_party/tinyxml2/tinyxml2.h:102-108`, zlib licence),
  compiled into `isa_decoder` and `isa_explorer`. Phase 1 uses it **only inside the test-only oracle
  library** (b2_decoder cross-check), never on a runtime path.
* CVE status re-checked 2026-12-09 (osv.dev list for tinyxml2, USN-9727-1, DHI-a6dk-e6ln-bvdn-3xn3):
  * CVE-2024-50614 / CVE-2024-50615 — reachable assertions in `XMLUtil::GetCharacterRef`, "TinyXML2
    through 10.0.0", CVSS 3.1 AV:N/AC:L/PR:N/UI:R/S:U/C:N/I:N/A:H (6.5, denial of service). 8.0.0 is
    in range. Upstream lists no fix; Ubuntu backported fixes on 2026-12-08 (USN-9727-1). In this
    copy `TIXMLASSERT` is a no-op unless `TINYXML2_DEBUG` is defined (`tinyxml2.h:82-96`), **but
    `tinyxml2.h:56-60` defines `TINYXML2_DEBUG` whenever `_DEBUG` (or `__DEBUG__`) is defined**, and
    MSVC defines `_DEBUG` for the `/MDd`/`/MTd` runtimes, i.e. in this project's `debug` preset
    (`CMakePresets.json`). So the assertions are compiled out in release/relwithdebinfo builds and
    are live (MSVC: `__debugbreak()`) in Debug builds of the oracle; no project build file defines
    `TINYXML2_DEBUG` explicitly.
  * CVE-2018-11210 — heap over-read in `XMLDocument::Parse` reported against 6.2.0; upstream
    determined it was improper use of the library (disputed). Re-surfaced 2026-11-30 as a Docker
    Hardened Images advisory.
  * Exposure: the oracle parses only the TOFU-pinned AMD XML (§5.4), offline, in a test process;
    a reachable assertion there can at worst stop a Debug test run (denial of service only).
* **Status:** **promoted** 2026-12-10 (after the owner closed the repository in VS Code) — see §5.5.

### 5.4 AMD machine-readable ISA XML — trust-on-first-use fetch (documented exception)

* **Channel:** new `gpuopen` kind in `tools/fetch_deps.py`. GET
  `https://gpuopen.com/download/machine-readable-isa/latest/`; redirects followed only to https on
  exactly `gpuopen.com`; the served name and `Content-Length` must equal the manifest's
  (`AMD_GPU_MR_ISA_XML_2026_08_06.zip`, 2,294,639) or the fetch fails closed before reading the
  body; archive Defender-scanned before extraction (the first, pinning fetch refuses `--no-scan`; a
  flagged archive is deleted); every member name and the declared uncompressed total (512 MiB cap)
  validated before anything is decompressed or written (`zip_members`, `safe_extract`); a Defender
  hit on the extracted tree rejects the artifact so no pin is recorded; member names and sha256
  recorded in the lock.
* **Result:** `302 https://gpuopen.com/download/AMD_GPU_MR_ISA_XML_2026_08_06.zip`, HTTP 200,
  `application/zip`, Last-Modified `Fri, 07 Aug 2026 16:14:36 GMT`, ETag `"0x8DEF49EF9C061A6"`.
  **TOFU pin sha256 `82404f1126761b7877595b622afa7e1f311f2f41e89a3abe9aaf8ad045c082e2`**
  (pinned 2026-12-09T16:45:02Z; a forced second download at 16:45:35Z reproduced it). Defender clean
  on the archive and on `third_party/amd_isa_xml/`. 10 members, no PE files:
  `amdgpu_isa_{rdna1,rdna2,rdna3,rdna3_5,rdna4,cdna1,cdna2,cdna3,cdna4,cdna5}.xml`.
* **Licence (read before any use):** the zip contains **no LICENSE file**. Every XML carries it in
  `<Spec><Document>`:

  ```xml
  <Copyright>Copyright (c) 2026 Advanced Micro Devices, Inc., or its affiliates.</Copyright>
  <Sensitivity>AMD Public Use.</Sensitivity>
  <License>MIT</License>
  ```

  `amdgpu_isa_rdna2.xml`: ReleaseDate 2026-02-20, SchemaVersion 1.1.1, ArchitectureName "AMD RDNA 2",
  ArchitectureId 6 (CDNA 5: 2026-08-03, schema 1.2.0; all others 2026-02-20, 1.1.1). Not
  confidential, not NDA: MIT permits reading the description and generating decoder tables from it.
  The XML itself is never committed (`third_party/` is git-ignored). Any committed table generated
  from it should carry the AMD copyright line and the MIT notice in `THIRD_PARTY_NOTICES.md`.
* **Correction handed to the integration step (the AMD machine-readable ISA entry of
  `docs/KNOWLEDGE_INDEX.md`; applied, the entry now records the first-hand check):** that entry's "MIT"
  came only from third-party descriptions. Primary source now: the `<Document><License>MIT</License>`
  element (with `<Copyright>Copyright (c) 2026 Advanced Micro Devices, Inc., or its affiliates.`
  and `<Sensitivity>AMD Public Use.`) in every XML of `AMD_GPU_MR_ISA_XML_2026_08_06.zip`
  (sha256 `82404f11…c082e2`), read 2026-12-09; the zip has no separate LICENSE file. Cite this
  section (§5.4) as the provenance of the licence claim.
* **Documented exception:** CLAUDE.md requires binaries from official vendor channels "with verified
  hashes/signatures". AMD publishes no hash or signature for this zip, so the pin is
  **trust-on-first-use**, approved by the owner (OA-3). Mitigations: official vendor host only,
  https only, fixed redirect host, exact name and length match, Defender scan, data-only content
  (XML, no executables), and the pin is permanent: every later fetch must reproduce the sha256 or
  fail. A re-published file is never re-pinned automatically; the owner reviews it and deletes the
  lock entry first.

### 5.5 Promotion blocked (both repos) — handed to the integration step

**Status: resolved; both repos promoted** (PresentMon 2026-12-09, isa_spec_manager 2026-12-10; see
*Resolution* below). The first part is the record of the refusal. Function names refer to the
2026-12-09 version of `security/audit_repo.py`, before the fix.

`audit_repo.py promote` was run for both repos (unmodified tool) and **refused** both
(`promote-refused` entries in `DEPENDENCY_AUDIT_LOG.jsonl`, reason "audit report does not describe
this quarantine directory"). Two independent causes:

1. **Tool bug.** `cmd_promote` compares `Path(report["path"]).resolve()` with the quarantine
   directory, but `write_report` stores the path redacted to `<repo>\...` (through `_redact_paths`).
   The comparison can never succeed for a tree under the repository, so every real promotion
   refuses. The tests promote from temporary directories outside the repo, which is why they pass.
2. **Directory handles.** The owner's VS Code (Git integration) held directory-watch handles on the
   `.git` folders of 16 quarantine repos, including `GPUOpen-Tools__isa_spec_manager`. NTFS refuses
   to rename a directory while a descendant is open, so the `shutil.move` in `cmd_promote` would
   fall back to copy + delete and could leave a half-moved tree with agent files already renamed.
   (This is also why the dev clone was "renamed" by moving its children into the new directory,
   with the tree digest checked before and after.) The fresh v2.6.1 clone was not watched when last
   checked.

Neither the report nor the tool was altered to get past the check. Promotion follows once the tool
is fixed and the handles are released (owner: close those repositories in VS Code's Source Control
view, or close that window).

**Resolution (wave-0 integration, 2026-12-09):**

* **Tool fixed** (`security/audit_repo.py` `cmd_promote`): the report path is accepted when it equals
  the redacted form of the quarantine directory (or, outside the repo, the real path). The move is
  now ONE atomic `os.rename`; on failure the neutralized agent files are renamed back and promotion
  is refused. There is never a `shutil.move` copy+delete fallback. Refusal reasons carry only
  `[WinError n] strerror`, never the absolute paths, and `_redact_paths` also covers repr-escaped
  paths inside JSON. One `promote-refused` record that had captured an absolute user path through
  `str(OSError)` was redacted to `<repo>` before its first commit. Regression tests:
  `test_promote_accepts_report_path_redacted_to_repo_root`,
  `test_promote_failed_rename_rolls_back_and_never_copies`,
  `test_redact_paths_covers_repr_escaped_paths_inside_json`.
* **`GameTechDev__PresentMon` (v2.6.1 @ `95d0312a`) — PROMOTED** to `third_party/GameTechDev__PresentMon`
  (tree digest `5420bd78…` verified at promotion; `AGENTS.md` → `AGENTS.md.quarantined-agent-instructions`).
* **`GPUOpen-Tools__isa_spec_manager` — PROMOTED 2026-12-10** to
  `third_party/GPUOpen-Tools__isa_spec_manager` (non-forced, 0 HIGH findings, tree digest
  `ddea2889…` verified at promotion). The first attempts were refused with `[WinError 5] Access is
  denied` because the owner's VS Code Git integration watched its `.git`; each refusal rolled back
  cleanly. After the owner closed that repository in VS Code, the atomic rename succeeded. It is
  compiled only into the test-only `vi_isa_oracle` used by `test_decoder_oracle`.
