# Architecture

This document describes studious-palm-tree as built: the design decisions, the build targets, and
how data moves through both tracks. Every hardware fact is either measured on the target machine
(`config/hardware_profile.json`, rendered as `docs/HARDWARE_PROFILE.md`) or cited in
`docs/KNOWLEDGE_INDEX.md`; anything else is marked *(unverified)*. Code is cited by file and symbol;
public headers are cited by their include path (`vi/tune/gates.h` is
`src/tune/include/vi/tune/gates.h`). Root causes and known limits found while building it are in
the integration notes at the top of `docs/PHASE1_DESIGN.md`; test evidence is in `STATE.md`.

## 1. Scope

One machine: a Lenovo Yoga Slim 7 14ILL10 with a Core Ultra 7 258V (logical processors 0–3 are
Lion Cove P-cores, 4–7 Skymont LP-E cores, no SMT), Arc 140V (Xe2) graphics, 32 GB LPDDR5X-8533
shared by CPU, GPU and NPU, a 1920×1200 60 Hz panel, Windows 11. Two tracks:

- **Track A — `vi_tune`:** finds the best settings for a game on this laptop by measurement, from
  outside the game: ETW frame capture, unelevated telemetry, limited-rights process control,
  journaled settings changes, paired and repeated runs, exact nonparametric statistics. It is
  validated on an in-tree stand-in renderer; the final target is GTA VI's official PC release
  (`docs/GTA6_PC_RELEASE_PLAYBOOK.md`).
- **Track B — console-translation study**, tested on inputs created in this repository plus this
  machine's own `kernel32.dll` and `ntdll.dll` (read from disk by the PE-parser and patcher tests):
  **B1** x86-64 analysis, patching and an ISA bridge that runs a patched guest natively; **B2**
  RDNA2 shader decode → SSA IR → interpreter → HLSL/DXIL on the Arc 140V; **B3** the D3D12
  stand-in renderer, shared with Track A.

Hard lines (no leaked or pirated builds, no NDA SDK material, no code derived from them, no
decryption or DRM circumvention, GPL code read for ideas only) are in `docs/SCOPE_AND_LEGAL.md`.

## 2. First principles and design decisions

The original, machine-generated project brief framed the work as *static recompilation* (as in
N64Recomp or XenonRecomp). The hardware facts point elsewhere:

| Fact | Consequence |
|---|---|
| The PS5's CPU is an x86-64 AMD Zen 2 (fact checks in `docs/KNOWLEDGE_INDEX.md`); the host is x86-64 Lion Cove + Skymont. | No instruction-set translation is needed: guest machine code can run natively. MIPS→C or PowerPC→C recompilers solve a problem this host does not have. |
| The host lacks AMD-only extensions: **SSE4a EXTRQ/INSERTQ raise #UD here** (CPUID 0x80000001:ECX[6] = 0, verified by execution). Neither side has AVX-512. | A compatibility scanner and patcher must find every unsupported or semantically hazardous instruction and rewrite, trap or emulate it. |
| `CPUID`, `RDTSC`, system calls and system libraries behave differently on the host. | Instruction virtualization plus HLE (reimplemented system functions), not CPU emulation. |
| PS5 shader binaries are RDNA2 code: open-source PS5 translation layers recompile them as such (KytyPS5, `docs/KNOWLEDGE_INDEX.md`); the host GPU is Intel Xe2. | The hard, irreducible problem is GPU translation: shader binaries → DXIL, command streams → D3D12. |
| Arc 140V ≈ 3.99 TFLOPS FP32 peak (2.54 measured best by `hw_probe`) and ≈ 136.5 GB/s shared memory bandwidth, vs PS5 10.28 TFLOPS and 448 GB/s. | About 2.6× less peak FP32 and 3.3× less peak bandwidth than a PS5. A console workload sized for 30 fps cannot be "ultra-smooth" here; the main levers are a lower internal resolution with XeSS upscaling and a 30 fps lock (Decision E). |

### Decision A — Execution model: native execution with static analysis and patching

```text
guest image ─► loader (ELF64 / PE32+) ─► decode + CFG ─► compat scan ─► patch plan ─► patched image
                                              │                                             │
                                              └─► C++ lifter (analysis, differential tests) │
                                                                                            ▼
                              imports bound: HLE registry | host allow-list | stub ─► native run
```

- **Default path:** map the guest at its preferred address, or rebase it when that range is taken
  (placeholder reservations, `src/runtime` `GuestAddressSpace`), apply relocations, bind imports,
  patch hazards, run natively.
  This is the model of Cxbx-Reloaded and Prosperity (`docs/KNOWLEDGE_INDEX.md`).
- **Patch-site rule:** a site of at least 5 bytes becomes `jmp rel32` to a trampoline in a code cave
  within ±2 GB; a shorter site must trap (#UD) and be emulated by a vectored exception handler. The
  compat scanner applies this rule (`src/recompiler/compat.cpp` `patch_strategy`). The patch planner
  refines it (`vi/recomp/patcher.h`): it grows the span over whole instructions of the same basic
  block until it reaches 5 bytes, keeps the trap for register-form EXTRQ/INSERTQ (and for the
  immediate forms when the host lacks BMI2 or SSE4.1), and refuses sites it cannot move safely
  (branch targets, RSP writes, relocations; any trap in a red-zone guest).
- **Replacements:** EXTRQ/INSERTQ exactly (PEXT/PDEP trampolines, or VEH emulation for the trapped
  forms); RCP/RSQRT as deterministic IEEE results, deliberately not bit-identical to either
  vendor's approximation; CPUID answered from a table; RDTSC rebased; MONITORX/MWAITX and
  MOVNTSD/MOVNTSS rewritten in place.
- **Lifting to C++** is a tool, not the foundation: for instrumentation and analysis, and every
  lifted function is differential-tested against native execution of the same bytes.

### Decision B — Graphics API: D3D12 with the Agility SDK

- The pinned XeSS SDK 3.0.2 ships XeSS-FG and XeLL interfaces for D3D12 only
  (`xefg_swapchain_d3d12.h`, `xell_d3d12.h`; XeSS-SR also has D3D11 and Vulkan headers), and
  DirectStorage queues are created on an `ID3D12Device` (`dstorage.h`, DirectStorage 1.4).
- The Agility SDK 1.621 runtime ships next to every D3D12 executable
  (`VI_D3D12_AGILITY_SDK_EXPORTS()`, `vi_copy_runtime_dlls`): the OS runtime alone reports shader
  model 6.8, the Agility runtime 6.10, verified by creating and executing the same kernel compiled
  for 6.6, 6.8, 6.9 and 6.10 (test case `gpu_shader_model_verified_by_execution`).
- Shaders are compiled with the pinned DXC 1.10.2611.19. B2 emits HLSL and compiles it with DXC
  instead of writing DXIL directly, because generated HLSL can be read, edited and re-run
  (`vi_gpu_xlat translate --source`). Vulkan would be the natural choice only for a SPIR-V front end
  (KytyPS5 recompiles RDNA2 shaders to SPIR-V).

Measured device facts that shape the backend (driver 32.0.101.8860): feature level 12_2,
`UMA = TRUE`, `CacheCoherentUMA = FALSE`, `GPUUploadHeapSupported = TRUE`, enhanced barriers
supported, `WaveLaneCountMin/Max = 16/32` (so B2 pins `[WaveSize(32)]`), groupshared limit 49,152
bytes, `WorkGraphsTier` 1.0 reported *(Intel support undocumented; treated as experimental)*.
Cooperative Vectors never reached retail; SM 6.10 LinAlg Matrix replaced it
(fact checks in `docs/KNOWLEDGE_INDEX.md`).

### Decision C — Memory model on 32 GB of shared memory

- One physical pool, ≈ 136.5 GB/s theoretical, shared by CPU, GPU and NPU. Bandwidth, not capacity,
  is the constraint (the consoles have 16 GB).
- `CacheCoherentUMA = FALSE`: CPU-written GPU data lives in write-combined pages that the CPU must
  never read. `src/gpu` `UmaAllocator` picks GPU upload heaps here: the CPU writes once, the GPU
  reads in place, no staging copy. The stand-in renderer's per-frame data uses a fence-reclaimed
  ring in that heap (`FrameRing`); B2 writes kernel arguments and input images once, sequentially,
  and reads results back through a readback buffer (`vi/gpu_xlat/dispatch.h`).
- Guest address space: placeholder reservations at fixed bases with 64 KiB granularity; the ISA
  bridge places image and code cave in one reservation so every trampoline is within rel32 reach.

### Decision D — Hybrid scheduling for 4 P + 4 LP-E cores, no SMT

Logical processors 0–3 are Lion Cove (efficiency class 1), 4–7 Skymont LP-E (class 0). **The LP-E
cores have no L3**: the 12 MB L3 serves the P-cores only; the LP-E cores share a 4 MB L2.

- Latency-critical threads get P-core CPU sets (soft affinity, `SetThreadSelectedCpuSets`) and high
  QoS. Microsoft's 2026 hybrid-CPU guidance: let critical threads float across 3–4 cores instead of
  pinning one.
- Streaming, decompression, verification and telemetry go to the LP-E cores with EcoQoS (the
  telemetry sampler threads and the DirectStorage streamer follow this rule).
- Power is shared: 17 W base and 37 W maximum turbo for CPU, GPU and NPU together. CPU spinning
  steals GPU power, so waits use high-resolution waitable timers: `vi::runtime::precise_sleep`
  spins only for a short final tail (250 µs by default), and the stand-in renderer's frame limiter
  calls `precise_sleep_until_qpc` with no spin tail at all.

### Decision E — Presentation target: 1920×1200 at 60 Hz

The panel is 1920×1200 at 60 Hz (measured). Output stays at the panel resolution; the internal
resolution is chosen per workload, with XeSS-SR as the upscaler. Console-designed content locks to
30 fps, exactly two refresh periods on this panel; `vi_tune`'s `cadence_lock` objective measures
that, and its default display-latency limit for frame-generation sweeps is four refresh periods.
Refresh periods come from the display mode or DXGI statistics, never from DWM timing (three
displays were attached during Phase 1, two of them at 100 Hz, and DWM reported 100 Hz while the
panel ran at 60 Hz).

### Decision F — The NPU is not used

Telemetry and audio are not machine-learning workloads, and NPU work would draw from the same
shared power budget. XeSS runs on the GPU, not the NPU. The NPU (Intel AI Boost) is enumerated
through DXCore and recorded only.

### Decision G — Toolchain

MSVC 14.51 (Visual Studio 2026) with the Windows SDK 10.0.28000 from Microsoft's NuGet packages, and
CMake 4.5.1 and Ninja 1.13.2 from the project venv; no admin rights. `tools/devenv.py` composes the
environment (an installed Windows SDK is preferred when one is registered). A corrupt installed MSVC
header was once bridged by a verified project-local overlay; the owner replaced the file on
2026-12-10, `tools/security/toolchain_integrity.py` now reports 0 corrupt files, and the overlay is
inactive (`security/DEPENDENCY_AUDIT.md`).

### Decision H — Security and clean room

Zero-trust supply chain: binaries only from official vendor channels, pinned by hash, Authenticode-
and Defender-checked (`tools/fetch_deps.py`, `config/deps.lock.json`); third-party source goes
through quarantine → static audit → promotion (`security/README.md`), and agent-instruction files
inside third-party trees are renamed on promotion because they are a prompt-injection surface. No
confidential console-SDK material; GPL code is never copied. The public `microsoft/GDK` repository
has not been cloned: its EULA binds on download; Microsoft Learn is used instead.

### Decision I — Track A acts only from outside the game

`vi_tune` never injects code and never reads or writes a game's memory. It reads frames from ETW and
power from unelevated counters, and changes only settings files, launch options and limited-rights
process knobs. The handles `src/procctl` opens carry only its tier masks, none of which includes
memory, thread-creation, handle-duplication or suspend rights; a direct launch (allowed only for
titles without kernel anti-cheat) keeps the creation handle just long enough to apply the
pre-resume knobs, then reduces it to the query-limited tier. Titles with any anti-cheat are capped
at tier T2; titles with kernel anti-cheat are started through their platform launcher or by the
owner, so no launch handle to them ever exists. Every change is written to an undo journal before
it is made and restored after the run, even across a crash (`vi_tune recover`).

## 3. Build structure

The root `CMakeLists.txt` requires MSVC, sets C++23 and the shared `vi_build_flags` interface
target (`/W4 /permissive- /arch:AVX2`, `/utf-8`, `/EHsc`; AVX2 is the verified ISA ceiling),
enables MASM at the top level (the recompiler's CPU-state harness and the bridge need it), and adds
each component under a `VI_BUILD_<X>` option. Outputs go to `build/<preset>/bin` and
`build/<preset>/lib`.

| Directory | Option | Targets | Links | Responsibility |
|---|---|---|---|---|
| `src/core` | always | `vi_core`, `vi_test_main`; `vi_add_test()` | — | JSON writer and strict RFC 8259 parser, CSV, SHA-256 (CNG), known folders, data directory, atomic writes, `UndoJournal`, frame statistics, QPC timer, logging, test framework, Agility export macro |
| `src/runtime` | `VI_BUILD_RUNTIME` | `vi_runtime`; `vi_runtime_probe.exe` | `vi_core` | topology and CPU sets, CPUID host ISA, thread and process policy (CPU sets, QoS, MMCSS, priority, memory priority), precise sleep, job system, guest address space, CPU micro-benchmarks |
| `src/gpu` | `VI_BUILD_GPU` | `vi_gpu` | `vi_core`, `vi::agility_sdk` | D3D12 device and capability dump, UMA allocator and frame ring, build-time DXC shaders, PSO library cache, GPU micro-benchmarks |
| `src/gpu_ext` | `VI_BUILD_GPU_EXT` | `vi_gpu_ext` | `vi_core`, `vi::agility_sdk` | XeSS SR/FG/XeLL probe, DirectStorage probe, DXCore NPU enumeration, frame-pacing harness |
| `src/recompiler` | `VI_BUILD_RECOMPILER` | `vi_recomp_asm` (object), `vi_recomp`; `vi_recomp.exe` | `vi_core`, Zydis, `vi_runtime` | ELF64/PE32+ loaders, Zydis decoder, CFG with jump tables, compat scanner, SSE4a VEH emulation, C++ lifter, patch planner and x86-64 emitter, MASM CPU-state harness |
| `src/capture` | `VI_BUILD_CAPTURE` | `vi_capture`, `vi_capture_pm_adapter` (object), vendored `vi_pm_presentdata` and `vi_pm_metrics`; `vi_capture.exe` | `vi_core`, `vi_runtime` | ETW present capture through the hash-locked PresentMon v2.6.1 subset, privilege probe, stale-session sweep, frame CSV and summary |
| `src/telemetry` | `VI_BUILD_TELEMETRY` | `vi_telemetry`; `vi_telemetry_probe.exe` | `vi_core`, `vi_runtime` | unelevated sampler (EMI energy, IGCL, PDH, battery, power mode), window summaries with validity rules, environment fingerprint |
| `src/procctl` | `VI_BUILD_PROCCTL` | `vi_procctl` | `vi_core`, `vi_runtime` | access tiers T0–T3, process knobs with read-back, journaled apply and restore, direct and URI launch, exit watcher, opt-in power-mode guard and background shaper |
| `src/refrender` | `VI_BUILD_REFRENDER` | `vi_refrender`, `vi_refrender_features` (object), optional `vi_pm_provider` (object); `refrender.exe` | `vi_gpu`, `vi_runtime`, `vi_core`; features add `vi_gpu_ext`, `vi::dxc` | the stand-in renderer: settings schema, feature registry, deterministic simulation, frame loop, in-process frame log, PresentMon markers |
| `src/isa_bridge` | `VI_BUILD_ISA_BRIDGE` | `vi_isa_bridge`; `vi_isa_bridge.exe` | `vi_recomp`, `vi_runtime`, `vi_core` | loads a PE32+ guest into one reservation, binds imports, applies patches, registers unwind data, guards SEH |
| `src/gpu_xlat` | `VI_BUILD_GPU_XLAT` | `vi_gpu_xlat`; `vi_gpu_xlat.exe` | `vi_core`; `vi_runtime`, `vi_gpu`, `vi::dxc` when those targets exist | code-object reader, RDNA2 decoder (tables generated at build time), IR and passes, interpreter, HLSL emitter, DXC compile, D3D12 dispatch |
| `src/tune` | `VI_BUILD_TUNE` | `vi_tune` | `vi_capture`, `vi_telemetry`, `vi_procctl`, `vi_runtime`, `vi_core` | manifests, settings editors and transactions, game adapter, learn mode, orchestrator, gates, scoring, statistics, planner, sweep runner, reports |
| `tools/vi_tune` | `VI_BUILD_TOOLS` and `VI_BUILD_TUNE_CLI` | `vi_tune_cli`, `vi_tune_exe` → `vi_tune.exe` | `vi_tune` | the command-line tool |
| `tools/hw_probe` | `VI_BUILD_TOOLS` | `hw_probe.exe` | `vi_runtime`, `vi_gpu`, `vi_gpu_ext` (+ `vi_capture`, `vi_telemetry`, `vi_procctl` when built) | the hardware profile |

Build helpers: `cmake/ViDeps.cmake` defines the imported targets `vi::agility_sdk`, `vi::dxc`,
`vi::directstorage`, `vi::pix` and `vi::xess`, builds Zydis from its audited source, and provides
`vi_copy_runtime_dlls()`; `cmake/ViShaders.cmake` provides `vi_compile_hlsl()` (HLSL → embedded
DXIL headers at build time); `src/capture/cmake/ViPresentData.cmake` stages the PresentMon subset
listed in `config/pm_subset.lock.json` and stops the configure step if a staged file's hash differs
from the lock or an include leaves the subset. Vendor SDK DLLs (XeSS, DirectStorage, DXC) are
loaded at run time from the executable directory, so a missing DLL is reported as "unavailable"
instead of stopping the process.

`vi_tune` does not link the renderer. `refrender.exe` is a separate process, and the contract
between them is its command line (`--dump-settings-schema`, `--bench-frames`, `--warmup-frames`,
`--out`) and its output files (`frames_inproc.csv`, `summary.json`), declared in
`config/games/refrender.json`. A real game is driven the same way, through its manifest.

| Executable | Purpose |
|---|---|
| `vi_tune.exe` | Track A: `doctor`, `games`, `plan`, `run`, `sweep`, `report`, `recover`, `learn` |
| `refrender.exe` | the stand-in renderer; `--dump-settings-schema` publishes its knobs |
| `vi_capture.exe` | capture one process (`--pid`, `--process-name`) or replay an `.etl` file into a frame CSV and summary |
| `vi_telemetry_probe.exe` | list telemetry sources, print the environment fingerprint, or sample for N seconds |
| `hw_probe.exe` | write `config/hardware_profile.json` (sections `cpu`, `gpu`, `gpu_ext`, `phase1`) |
| `vi_runtime_probe.exe` | print the CPU, memory and power probe as JSON |
| `vi_recomp.exe` | `info`, `disasm`, `cfg`, `scan`, `lift`, `patch-plan` |
| `vi_isa_bridge.exe` | `load` a guest DLL with a report, or `call` one of its exports |
| `vi_gpu_xlat.exe` | `translate` a corpus kernel to HLSL (and optionally DXIL and IR) and `--run` it on the GPU |

## 4. Track A: how a `vi_tune` sweep works

### 4.1 Inputs

A game is described by a manifest, `config/games/<id>.json` (schema in `vi/tune/manifest.h`;
`config/games/_template.json` is the starting point), plus an optional git-ignored overlay
`<id>.local.json` written by learn mode. The manifest names the settings files and their formats
(`json_pointer`, `xml_value_attr`, or `binary` snapshot-only), the knobs, how to find and launch
the process (`direct`, `uri`, `manual`, or `forbidden_for_sweeps`), the anti-cheat tier cap, and
the benchmark (fixed frames or fixed seconds; how the measurement window is selected). Every fact
and knob carries a provenance: `in-tree`, `documented`, `observed-on-this-machine` or
`unverified`, and only `in-tree` or `observed-on-this-machine` knobs can be written. The loader
rejects a kernel anti-cheat title combined with a direct launch or a tier above T2. The stand-in
renderer's knobs come from its own schema at run time (`knobs_from`).

### 4.2 Data flow

```text
manifest (+ overlay, + knobs from refrender --dump-settings-schema)
   │
   ▼
planner: ofat | grid | halving; randomized paired blocks (default 6 or more, see 4.3); seed;
         time budget
   │
   ▼
preflight once: capture privilege and mode, pending undo journal (refuse, exit 6), AC power,
                power mode, stale ETW sessions, environment fingerprint, idle power baseline
   │
   ▼  every planned run, with a cooldown between runs; a null-workload run comes first when the
   │  manifest defines one (the noise floor)
   ▼
┌─ orchestrator (src/tune) ────────────────────────────────────────────────────────────┐
│ settings transaction: journal → content-addressed backup → atomic write → verify     │
│ opt-in only: power-mode guard, background shaper (dry-run text shown first)          │
│ telemetry sampler start, then a calibration kernel on a P-core (thermal covariate)   │
│ launch (direct | uri | manual) and find the process                                  │
│ capture: ETW session (vi_capture) or the renderer's frames_inproc.csv                │
│ process knobs within the tier cap, read back; 10 Hz focus sampling                   │
│ measurement window → stop capture and telemetry → settings drift check → restore all │
└──────────────────────────────────────────────────────────────────────────────────────┘
   │  run_###/: frames.csv, telemetry.jsonl, env.json, knobs.json, settings_hashes.json,
   │            summary.json
   ▼
validity gates → scoring → sweep_journal.jsonl (append-only; a sweep resumes from it)
   │
   ▼
report: paired sign-flip p, Hodges–Lehmann shift with exact interval, Holm correction,
        drift checks, noise floor → report.json, report.md, results.csv
```

The sweep directory defaults to `%LOCALAPPDATA%\studious-palm-tree\tune\runs\<game>-<time>\`
(`VI_DATA_DIR` overrides the data directory); the undo journal lives in `...\journal`.

### 4.3 Components on the path

- **Capture (`src/capture`).** A real-time ETW session analysed by PresentMon's `PresentData`
  library and metrics calculator, compiled from a hash-locked v2.6.1 subset. Live sessions need
  *Performance Log Users* membership or an elevated token; replaying an `.etl` file needs neither.
  PresentData holds some completed presents until later events arrive, which lost up to about 2 s
  of frames at stop; `PmSession::release_deferred_at_end()` now releases the completed ones after
  the trace ends (real-time sessions only, so replay still matches the PresentMon console). A
  capture never reports a swap chain's first present or its last displayed present.
- **Telemetry (`src/telemetry`).** One thread per source, each storing the QPC time, the source's
  own timestamp and raw cumulative counters; `summarize()` integrates energy and busy time over any
  window on the same QPC timebase as the capture and marks the window invalid when a source does not
  cover it. Sources: EMI (RAPL package, cores, GPU, DRAM energy), IGCL (Authenticode-checked
  `ControlLib.dll`), PDH (per-core actual frequency, GPU engine load), battery, power mode. No
  unelevated temperature source exists on this machine; throttling is inferred from proxies.
- **Process control (`src/procctl`).** The only process-access masks it requests are tiers T0 (no
  handle) to T3 (`PROCESS_SET_INFORMATION`); none contains memory, thread-creation,
  handle-duplication or suspend rights (`static_assert` in `vi/procctl/procctl.h`). Every handle is
  checked against the process creation time to defeat PID reuse.
- **Tuning engine (`src/tune`).** Every external effect sits behind an interface
  (`vi/tune/interfaces.h`: file system, clock, launcher, elevation, capture, telemetry, process
  control, owner prompt), so the tests inject fakes and never launch a game or touch a real
  settings file. Validity gates (`vi/tune/gates.h`): capture health, knobs achieved, no power
  events, valid telemetry, foreground ≥ 99 %, no settings drift, unchanged environment, enough tail
  frames for a 1 % low (≥ 1,901 app frames: ⌈0.01 n⌉ ≥ 20), no missing frames, clean process exit.
  The sweep directory records the driver, HAGS state and refresh rate at the start, and
  `vi_tune sweep --resume` refuses to continue when one of them has changed since. Objectives
  (`vi/tune/scoring.h`): `smoothness` (app-cadence 1 % low; display latency capped when frame
  generation or latency knobs vary), `latency`, `efficiency` (frames per package watt) and
  `cadence_lock`.
- **Statistics (`vi/tune/stats.h`).** The run is the unit (frames are autocorrelated). With n
  paired blocks the smallest sign-flip p is 2/2^n (2/64 for n = 6), so Holm across k candidates can
  reach α = 0.05 only when k × 2/2^n ≤ 0.05. `vi_tune sweep` therefore picks the smallest block
  count that satisfies this (6 for one candidate, 7 for two or three, 8 for four to six); an
  explicit smaller `--reps` is accepted, and the report is then marked "insufficient power".
  `report.json` records this in its `power` block.
- **Stand-in renderer (`src/refrender`, B3).** A deterministic D3D12 workload: simulation jobs,
  particles, a procedural scene, an upscaler seam, tonemap and a frame-id HUD. Feature seams
  (`vi/refrender/feature.h`) register the native paths and XeSS-SR, XeSS-FG (requires XeLL), XeLL
  and a DirectStorage streamer that verifies every byte. It writes its own frame log
  (`frames_inproc.csv`), the in-process ground truth for the capture tests, and emits Intel
  PresentMon frame-id markers so an ETW window can be selected by frame id.

## 5. Track B: the translation pipelines

### 5.1 B1 — x86-64 patcher and ISA bridge

```text
guest DLL (tests/unit/isa_bridge/guest, built in-tree with AMD-only instructions)
   │
   ▼
vi_recomp: PE32+ loader ─► Zydis decode ─► CFG ─► compat scan (host CPUID features) ─► patch plan
   │                                                                                       │
   │                                    x86-64 emitter: trampolines, PatchData (CPUID table, TSC)
   ▼                                                                                       │
vi_isa_bridge GuestModule::load: one reservation = image + cave ◄──────────────────────────┘
   ├─ imports → HLE registry | allow-listed host exports | stub that raises a fail-loud exception
   ├─ one growable function table: the image's .pdata plus unwind ranges for every trampoline
   └─ SEH guard; a vectored handler restores the guest MXCSR if an RCP/RSQRT operand faults
   ▼
native execution; tests compare it with the reference models over 1000 seeded inputs per export
```

The bridge refuses what it cannot run safely: other machine types, TLS directories, delay-load
imports, sections both writable and executable, and relocation-stripped images whose preferred
base is taken. No page is ever writable and executable at once. The CPU-state harness (MASM) runs
each replacement class against random register and flag states.

### 5.2 B2 — RDNA2 shaders to DXIL

```text
tests/gpu_corpus/kernels/*.cl ─(WSL clang-18, offline)─► out/*.o  (gfx1030 wave32, committed,
                                                                   hash-locked by build_corpus.py)
AMD ISA XML ─(tools/gen_rdna2_tables.py at build time; never committed)─► decoder tables
   │
   ▼
code_object::parse ─► decoder ─► ir::translate: SSA CFG, explicit EXEC predication, uniformity
   │                                                     │
   ▼                                                     ▼
interp::run (CPU, wave32 steppers, shared LDS)      hlsl::translate → DXC -O3 → DXIL
   │                                                     │
   │                          dispatch::Executor on the Arc 140V (VI_D3D12_DEBUG / VI_D3D12_GBV
   │                          turn on the debug layer and GPU-based validation)
   ▼                                                     ▼
compared with each other and with the C++ references in tests/gpu_corpus/ref
```

The tests require integer buffers to match bit for bit and float buffers to stay within the
corpus manifest's `ulp_budget` (0 for 13 kernels, 1 for `k02_saxpy_f32` and `k04_f32_alu`). In the
waves 3–4 integration run every kernel showed a maximum difference of 0 ULP, so all 15 matched bit
for bit (`STATE.md`).

The emitted shader pins `[WaveSize(32)]`, takes each wave's index from a groupshared counter so
that lane L of wave W is RDNA2 work-item W × 32 + L, and runs the machine CFG as a wave-uniform
dispatcher; every `s_barrier` leaves that dispatcher for one group-uniform scheduling loop that
holds the only group sync, as D3D requires. An Intel driver-compiler miscompile on loop-carried
variables (UMD 32.0.101.8860) is worked around by salting those writes with a root constant that is
always zero; `vi_gpu_xlat ... --no-salt` reproduces the fault (re-test command in the wave-3/4
notes of `docs/PHASE1_DESIGN.md`). NaN bit patterns follow one documented rule shared by the
interpreter and the shader (`vi/gpu_xlat/ir.h`).

## 6. Tools around the code

| Tool | Role |
|---|---|
| `tools/devenv.py` | build environment: `build <preset>` (configure, build, ctest) or `-- <command>` |
| `tools/fetch_deps.py` | fetch and verify pinned dependencies (`config/deps.manifest.json` → `config/deps.lock.json`) |
| `tools/ci/check_must_run.py` | fail a milestone when any required test in `config/must_run.json` is missing, skipped, not run or failed |
| `tools/gpu_corpus/build_corpus.py` | `--check` the committed gfx1030 corpus; `--build` regenerates it (needs WSL with clang-18) |
| `tools/gen_rdna2_tables.py` | generate the decoder tables from AMD's ISA XML at build time |
| `tools/hw_probe/` | `hw_probe.exe`, `host_inventory.py` and `render_profile.py`: measure and render the hardware profile |
| `src/capture/tools/pm_subset_lock.py` | `--check` or `--update` the PresentMon subset lock |
| `tools/campaign/run_campaign.py` | the one-command measurement campaign; procedure in `RUNBOOK.md`, output format in `docs/measurements/README.md` |
| `tools/ingest_dump/`, `tools/ingest_ref_docs/` | offline inventory of user-supplied binaries (never decrypts) and indexing of public documentation (its provenance gate refuses confidential SDK material) |
| `security/audit_repo.py`, `tools/security/toolchain_integrity.py` | quarantine audit and promotion; MSVC header integrity check |

## 7. Deviations from the original brief

| Brief | Adopted | Why |
|---|---|---|
| Static recompilation as the core mechanism | Native execution with patching; lifting as a tool | x86-64 guest on an x86-64 host (§2) |
| Target 1920×1080 | 1920×1200 at 60 Hz | measured panel mode |
| Coherent UMA zero-copy | Write-combined-aware UMA: GPU upload heaps, no CPU reads | `CacheCoherentUMA = FALSE` measured |
| SM 6.8–6.10 with Cooperative Vectors on XMX | SM 6.10 through Agility 1.621, verified by execution; per-feature capability checks | Cooperative Vectors were removed upstream (LinAlg Matrix replaces them) |
| NPU offload of audio and telemetry | NPU unused | not ML work; shared power budget |
| An engine-specific layer for one title | Track A game manifests for owned PC releases only | there is no legitimate console build to target |

Inputs from the brief that were rejected (leak-port repositories, non-existent repositories, leaked
SDK archives) are listed in `docs/SCOPE_AND_LEGAL.md`.

## 8. Future work

This replaces the Phase 0 roadmap. The release-day steps for GTA VI are in
`docs/GTA6_PC_RELEASE_PLAYBOOK.md`; the items below are optional study directions.

- **Measurements first.** Run the quiet-machine campaign (`tools/campaign/run_campaign.py`) so
  that capture and telemetry overheads, the noise floor and frame-generation ETW behaviour are
  measured before any tuning result is published. The GTA V Enhanced rehearsal (learn mode, then a
  small sweep on observed knobs) remains optional.
- **Track A.** A reversible command that applies a sweep's winning configuration (today every
  setting is restored after each run); more objectives and planners as real titles need them.
- **Generic HLE (former Phase 2).** The bridge already binds PE imports to an HLE registry, an
  allow-list of host exports or fail-loud stubs, and virtualizes CPUID and the TSC. Still open: ELF
  guests in the bridge (the loaders already parse ELF64), a system-call dispatch interface, a guest
  thread model on the job system, TLS directories and delay-load imports. Validated only with
  in-tree or openly licensed test programs.
- **Performance studies on the 258V (former Phase 3).** AC versus battery and sustained versus
  boost power envelopes, P versus LP-E placement, write-combined memory write patterns, PSO-compile
  throughput on P versus LP-E cores, XeSS preset and quality trade-offs, and wave32 divergence costs
  on Xe2. Several can be expressed as `vi_tune` sweeps of the stand-in renderer's knobs
  (`upscaler`, `xess_quality`, `render_scale`, `self_cpu_sets`, `pso_cache`).
- **Track B limits** (from the integration notes): intra-wave ordering of global-memory accesses
  and inter-wave spin-waits without `s_barrier` are not handled by the B2 backend; decoder text
  formatting outside the corpus encodings is not checked against LLVM; the Intel miscompile has not
  been reduced to a minimal shader for a bug report.
