# VI-NATIVE — Architecture (Phase 0)

> Status: Phase 0 foundation. Every factual claim here is either **measured on this machine**
> (see `config/hardware_profile.json`) or **cited** (see `docs/KNOWLEDGE_INDEX.md`). Anything
> not yet verified is marked *(unverified)*.

## 1. Scope (read first)

VI-NATIVE is a **title-agnostic** native runtime + binary-analysis toolkit for exactly one machine
(Lenovo Yoga Slim 7i 14ILL10: Core Ultra 7 258V, Arc 140V, 32 GB LPDDR5X-8533, Windows 11). It
studies how x86-64 console-class binaries (AMD Zen 2 + RDNA2 platforms) could execute natively on
Lunar Lake + Xe2, and builds the reusable pieces: hardware characterization, a D3D12/Xe2 backend,
a hybrid-core scheduler, guest memory management, and x86-64 loaders/analysis/patching/lifting.

**Single-machine project, private now, public portfolio release planned (rules:
`docs/SCOPE_AND_LEGAL.md`, revised 2026-12-09).** Two tracks: **Track A** — a game-performance
tuning kit for this laptop, applied from outside the game (rehearsal target GTA V Enhanced if owned,
final target GTA VI's official PC release); **Track B** — a console-translation engineering
playground on legitimate inputs. Hard lines: no leaked/pirated builds (every current GTA VI "PC
port" uses the leaked console build), no leaked NDA SDKs (GDKX), no code derived from them, no
decryption code. GPL references are read for architecture ideas only and never copied (original
code only, so the project license stays open). Phase 1 design: `docs/PHASE1_DESIGN.md`.

## 2. First principles: what actually has to be solved?

The original brief framed the problem as *static recompilation* (as in N64Recomp / XenonRecomp).
That framing does not survive contact with the hardware facts:

| Fact (verified) | Consequence |
|---|---|
| PS5 and Xbox Series X\|S CPUs are **x86-64 AMD Zen 2**; the host is **x86-64** Lion Cove + Skymont. | No ISA translation is required. Guest machine code can run **natively** on the host. MIPS→C / PPC→C recompilers solve a problem we don't have. |
| The host lacks AMD-only extensions a Zen 2 binary may contain — **SSE4a EXTRQ/INSERTQ raise #UD on this CPU** (CPUID 0x80000001:ECX[6]=0, verified by execution). AVX-512 is absent on both sides. | A **static compatibility scanner + patcher** is required: find every host-unsupported or semantically hazardous instruction and rewrite/trap/emulate it. |
| System calls, `CPUID`, `RDTSC`, privileged instructions behave differently or must be virtualized. | **HLE dispatch** (system-library reimplementation) + instruction virtualization, not CPU emulation. |
| The GPUs are **AMD RDNA2** (console command processors + RDNA2 shader ISA); the host GPU is **Intel Xe2**. | The hard, irreducible problem is **GPU translation**: command streams → D3D12, RDNA2/console shader binaries → DXIL, plus offline PSO generation. |
| Host GPU ≈ **3.99 TFLOPS FP32** and **~136.5 GB/s shared** bandwidth vs PS5 **10.28 TFLOPS / 448 GB/s** (Series X 12.15 TF / 560 GB/s). | Any console workload tuned for 30 fps would be **GPU- and bandwidth-bound by ~2.5–3.3×** here. Render-resolution reduction + XeSS is mandatory; "ultra-smooth 1080p" for a current-gen AAA workload is not achievable on this SoC. |

### Decision A — Execution model: *native execution + static analysis/patching*, lifting only where it pays

```
guest image ──► loader (ELF/PE) ──► CFG recovery ──► compat scan ──► patch plan ──► mapped & patched image
                                          │                              │               runs natively
                                          └──► lifter (C++) ◄────────────┘               │
                                               hot/odd functions only                    ▼
                                               differential-tested vs native        HLE dispatch (syscalls,
                                                                                    system libraries)
```

* **Default path:** map guest segments at their expected addresses (placeholder reservations +
  `MapViewOfFile3`, `src/runtime/guest_memory`), apply relocations, rebind imports to HLE shims,
  patch hazards, run natively. This is the Cxbx-Reloaded / WinDurango / Prosperity model.
* **Patching:** ≥5-byte sites → `jmp rel32` to a trampoline in a ±2 GB code cave; shorter sites →
  trap (`#UD`/`int3`) + vectored-exception emulation. The SSE4a VEH emulator in
  `src/recompiler` proves the trap-and-emulate path on this exact CPU.
* **Static recompilation (lifting to C++)** is kept as a *tool*, not the foundation: for
  instrumentation, for hot functions worth re-optimizing for Lion Cove (e.g., to widen to AVX2 /
  AVX-VNNI), and for sites that cannot be patched in place. Every lifted function is
  **differential-tested against native execution** of the same bytes (Phase 0 harness).

### Decision B — Graphics API: native **D3D12** (Agility SDK 1.621), not Vulkan

Rationale (all verified): Intel's primary, most-optimized Windows driver path is D3D12; **XeSS
Frame Generation and XeLL are D3D12-only** (XeSS 3.0.2 README); **DirectStorage** GPU decompression
is D3D12-only; **PIX** day-one support for Agility 1.621; GPU Upload Heaps are supported here.
Vulkan remains a valid alternative only if a future GPU-translation front-end emits SPIR-V natively
(as KytyPS5/AnyPS5 do); the IR→DXIL path via generated HLSL + DXC is chosen for debuggability.

Measured device facts that shape the backend (driver 32.0.101.8860, OS runtime):
* `UMA = TRUE`, **`CacheCoherentUMA = FALSE`**, `IsolatedMMU = TRUE` → CPU-written GPU data lives
  in **write-combined** pages; CPU must never read from them. The brief assumed coherent UMA —
  refuted.
* `GPUUploadHeapSupported = TRUE` → persistent CPU-write/GPU-read buffers without staging copies.
* FL 12_2, RT tier 1.1, mesh shader tier 1, sampler feedback 1.0, enhanced barriers TRUE,
  `WorkGraphsTier` reported 1.0 *(Intel support undocumented — treat as experimental)*.
* **Shader model: 6.8 on the OS runtime, 6.10 with the exe-local Agility 1.621 runtime** —
  verified by creating *and executing* the same compute kernel compiled as cs_6_6/6_8/6_9/6_10
  (`src/gpu`, test `gpu_shader_model_verified_by_execution`, driver 32.0.101.8860). Every VI-NATIVE
  executable therefore ships the Agility runtime (`VI_D3D12_AGILITY_SDK_EXPORTS()`). Individual
  optional SM 6.9/6.10 features (SER, OMM, LinAlg Matrix tiers) still need per-feature caps checks.
* **Cooperative Vectors never shipped** (preview only, removed from DXC 1.10.2605.2); its
  successor is SM 6.10 LinAlg Matrix. The brief's "Cooperative Vectors on XMX" is obsolete.

### Decision C — Memory model on 32 GB UMA

* One physical pool shared by CPU, GPU and NPU at ~136.5 GB/s theoretical. **Bandwidth, not
  capacity, is the constraint** (32 GB > the consoles' 16 GB).
* Allocation strategy (`src/gpu/uma_allocator`): GPU-upload heap for dynamic CPU→GPU data;
  default heaps for GPU-only targets; no CPU readback from WC memory; ring sub-allocation with
  fence-based reclamation for per-frame data (zero staging copies).
* Guest address space: placeholder-based reservations at fixed bases, 64 KB granularity, code caves
  within ±2 GB for rel32 trampolines (`src/runtime/guest_memory`).

### Decision D — Hybrid scheduling for 4 P + 4 LP-E, no SMT

Measured: logical 0–3 are Lion Cove (EfficiencyClass 1), 4–7 Skymont LP-E (EfficiencyClass 0).
**LP-E cores have no access to the 12 MB L3** (it serves the P-cores only); they share a 4 MB L2.

* Latency-critical work (main/render-submit/guest critical threads) → P-core CPU sets (soft
  affinity via `SetThreadSelectedCpuSets`) + HighQoS. Microsoft's 2026 hybrid guidance: let
  critical threads float across ≥3–4 cores instead of hard-pinning one core.
* Streaming, decompression, telemetry, background I/O → LP-E CPU sets + **EcoQoS**
  (`THREAD_POWER_THROTTLING_EXECUTION_SPEED`).
* Power is shared: **17 W base / 37 W max turbo** for CPU+GPU+NPU. CPU spin-waiting steals GPU
  power → use high-resolution waitable timers (`precise_sleep`) instead of busy loops in pacing.

### Decision E — Presentation target: **1920×1200 @ 60 Hz** (measured), not 1080p

The panel is 16:10 1920×1200 at 60 Hz (`Win32_VideoController`). Target: output 1920×1200, internal
resolution chosen per workload with **XeSS-SR** (XMX path on Arc), frame cadence locked to **30 fps
(exact 2:1 on 60 Hz)** for console-designed content; 60 fps only where the workload fits. XeSS-FG
(frame generation) is available on D3D12 but adds latency and requires XeLL; evaluate per workload.

### Decision F — NPU (Intel AI Boost, ~47 TOPS INT8)

Not used in the runtime. Audio mixing/telemetry are not ML workloads; dispatching them to the NPU
would add power draw inside the shared SoC budget for no gain. XeSS runs on the GPU's XMX engines,
not the NPU. The NPU is enumerated (DXCore `GENERIC_ML`) and recorded only.

### Decision G — Toolchain

MSVC 14.51 (VS 2026 Community) + Windows SDK 10.0.28000 from Microsoft's NuGet packages (no admin)
+ CMake 4.5.1 / Ninja 1.13.2 from the project venv. `tools/devenv.py` composes the environment
deterministically. clang-cl is optional (later, for compiling large generated code faster).
A corrupted installed MSVC header is bridged by a verified, project-local overlay
(`tools/security/toolchain_integrity.py`); see `security/DEPENDENCY_AUDIT.md`.

### Decision H — Security & clean-room

Zero-trust supply chain (pinned, hash-verified, Authenticode-checked, Defender-scanned deps);
quarantine → static audit → promote for any third-party source; agent-instruction files
(`CLAUDE.md`, `AGENTS.md`, …) inside third-party trees are neutralized on promotion (prompt-
injection surface). No confidential console-SDK material; GPL code is never copied into this
tree. The public `microsoft/GDK` repo is **not** cloned: its EULA binds anyone who obtains it and
prohibits reverse engineering — Microsoft Learn docs are used instead.

## 3. Component map

| Path | Library / exe | Responsibility |
|---|---|---|
| `src/core` | `vi_core`, `vi_test_main` | JSON writer, test framework, QPC timing, logging, Agility export macro |
| `src/runtime` | `vi_runtime` | topology (CPU sets), CPUID host-ISA model, thread policy (CPU sets/QoS/MMCSS), job system, guest memory, CPU microbenchmarks |
| `src/gpu` | `vi_gpu` | D3D12 device/caps, UMA allocator + ring, build-time DXC shaders, PSO cache, GPU microbenchmarks |
| `src/gpu_ext` | `vi_gpu_ext` | XeSS SR/FG/XeLL probe, DirectStorage 1.4 probe/bench, DXCore NPU enumeration, frame-pacing harness |
| `src/recompiler` | `vi_recomp`, `vi_recomp` CLI | ELF64/PE32+ loaders, Zydis decoder, CFG + jump tables, compat scanner, SSE4a VEH bridge, C++ lifter + differential tests |
| `tools/hw_probe` | `hw_probe` | aggregates all probes → `config/hardware_profile.json` |
| `tools/ingest_dump` | Python | title-agnostic inventory of user-supplied files: hashes, formats, ELF/PE metadata, encryption detection (never decrypts) |
| `tools/ingest_ref_docs` | Python | offline public-doc indexer (SQLite FTS5) with a provenance gate refusing confidential SDK docs |
| `security/` | Python | repo audit + promote, toolchain integrity, dependency audit records |

## 4. Deviations from the original brief (and why)

| Brief | Adopted | Why |
|---|---|---|
| Static recompilation as the core mechanism | Native execution + patching; lifting as a tool | x86-64 guest on x86-64 host (§2) |
| Target 1920×1080 | 1920×1200 @ 60 Hz | measured panel mode |
| Coherent UMA zero-copy | WC-aware UMA: GPU-upload heaps, no CPU reads of WC pages | `CacheCoherentUMA = FALSE` measured |
| SM 6.8–6.10 incl. Cooperative Vectors on XMX | SM 6.10 via Agility 1.621 (verified by execution); per-feature caps gating; CoopVec dropped | OS runtime only reports 6.8; CoopVec removed upstream (LinAlg Matrix replaces it) |
| NPU offload of audio/telemetry | NPU unused | not ML work; shared power budget |
| Clone community "VIctory" / PS5-port repos | Rejected | derived from DMCA-disabled GTA VI leak ports; one owner "EAC Bypasser 123" |
| `nullbrik/RageForge`, `Sahilg93/arm64-recompiler` | n/a | do not exist (HTTP 404) |
| `src/rage/` engine-specific layer | Deferred to Track A game adapters (owned PC releases only) | no legitimate console build to target |
| Use leaked/NDA GDKX docs as "behavioral reference" | Refused by tooling | confidential material breaks clean-room separation |
| Clone `microsoft/GDK` | Learn docs only | GDK EULA binds on download, bans RE |

## 5. Interfaces between components

* `vi::runtime::probe_cpu(bool bench)`, `vi::gpu::probe_gpu(bool bench)`,
  `vi::gpu_ext::probe_gpu_ext(bool bench)` → `vi::json::Value` (aggregated by `hw_probe`).
* `vi_recomp info|disasm|cfg|scan|lift` — JSON outputs consumed by later analysis stages.
* `tools/ingest_dump` → `dumps/analysis/{manifest,modules}.json`, `SUMMARY.md`.
* `vi::runtime::HostIsa` feature names → recompiler compat scanner `--host-features`.
