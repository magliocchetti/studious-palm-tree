# STATE — read this first

_Last updated: 2026-12-11 (Phase 0 complete; Phase 1 design complete; **Phase 1 waves 0–4
complete**; owner decision: finalize now — campaign script, cleanup, docs — then park the project
until GTA VI's official PC release). Project name: **studious-palm-tree**. Public portfolio release
planned (see `docs/SCOPE_AND_LEGAL.md`)._

## Phase 1 waves 3–4 — COMPLETE ✅ (2026-12-11)

Integration evidence (clean `build/release`, `--clean-first`, 1,013 build steps, all owner gates
active — Performance Log Users and Graphics Tools after the owner's reboot): **0 compiler/linker
warnings** · **ctest: 139 tests, 0 failed, 0 skipped** (the four OA-4 integration tests ran live:
`capture_oracle`, `capture_oracle_fg`, `procctl_self_vs_external`, `tune_e2e_etw` ≈ 640 s) ·
**`check_must_run --wave W4 --cumulative --gate OA-1 --gate OA-3 --gate OA-4 --gate OA-5`: 137
required, 137 passed, 0 offenders** · pytest **471 passed, 1 skipped** · `build_corpus.py --check`
OK · `pm_subset_lock.py --check`: 58 files match. Six components, each implemented and then
independently reviewed; the first all-gates integration run failed 3 live-ETW tests, whose root cause
was then fixed and reviewed again (below).

| Component | Delivered | Review |
|---|---|---|
| `tune_cli` (A) | `vi_tune.exe`: `doctor`, `games list/show`, `plan`, `run`, `sweep` (resumable), `report`, `recover` (with a reviewed discard path), `learn`; restorers registered before any restore; default DisplayLatency p99 limit (4 refresh periods) for smoothness sweeps over frame-generation/latency knobs; Ctrl+C finishes the current run | 5 defects fixed (Ctrl+C reached the launched title and a broken run was journaled; power count could show 0 candidates; …) |
| `refrender_features` (B3/A) | XeSS-SR upscaler, XeSS-FG proxy swap chain, XeLL latency hook, DirectStorage streamer with every byte verified; SDK DLLs loaded at run time, availability listed in the schema (unavailable → exit 5) | 5 defects fixed (incl. DirectStorage `drain()` returning with requests in flight) |
| `b2_ir` (B2) | SSA IR from the decoder (CFG, typed values, explicit EXEC predication, uniformity), semantics table for the 86 corpus opcodes with ISA-guide page citations, passes, deterministic interpreter: 15 kernels × 3 seeds match the C++ references | 4 defects fixed (incl. a stack overflow when the first instruction is a loop target) |
| `b1_bridge` (B1) | `vi_isa_bridge`: loads a PE32+ guest into one reservation (preferred base or rebased), HLE/allow-list/fail-loud import stubs, patched AMD-only instructions with per-boundary unwind data (14 trampolines, 262 boundaries), SEH across guest frames | 5 defects fixed (double VEH teardown, ignored `RELOCS_STRIPPED`, …) |
| `a_validation` (A) | 4 integration tests: ETW capture vs the renderer's own frame log (with and without frame generation), procctl self-applied vs external policy, full `vi_tune` sweep over live ETW | 4 defects fixed (an assertion that could never fail, …) |
| `b2_backend` (B2) | IR → HLSL compute shader (`[WaveSize(32)]`) → DXIL (pinned DXC) → Arc 140V: every corpus kernel matches the interpreter and the C++ references bit for bit, under the debug layer and GPU-based validation | 4 defects fixed in review; integration fixes below |
| integration fixes | **Live capture lost the last frames:** PresentData only releases a completed present once later events arrive (DWM flip-frame-type and frame-id deferrals; three displays here), so up to ~2 s of presents were dropped at stop. Fixed with an end-of-trace release of completed presents, refrender post-roll frames plus a wait for the last present, and windows selected by frame id (`benchmark.window`). **`b2_backend`:** barriers moved out of the wave-uniform dispatcher into one group-uniform scheduling loop; compiles at `-O3` again — the earlier `-Od` hid an **Intel driver-compiler miscompile** (UMD 32.0.101.8860), now worked around by salted loop-carried writes; a documented NaN-bit rule shared by interpreter and GPU; LDS sync points (D3D has no wave memory scope). XeLL report attribution fixes the 1-in-24 flake (libxell sometimes mislabels a report) | both fixes independently reviewed: pass after fixes (comment corrections only) |

Root-cause citations, the re-test command for the driver bug and the known limits (global-memory
ordering within a wave is not handled; the XeLL mislabel cause is unproven) are in the wave-3/4
notes at the top of `docs/PHASE1_DESIGN.md`.

## Phase 1 wave 2 — COMPLETE ✅ (2026-12-10)

Integration evidence (clean `build/release`, `--clean-first`, 770 build steps): **0 compiler/linker
warnings** · **ctest: 97 tests, 0 failed** — skipped only `test_capture_live` (OA-4) and
`test_refrender_gbv` (OA-5), both gated by design · **`check_must_run --wave W2 --cumulative
--gate OA-1 --gate OA-3`: 96 required, 96 passed, 0 offenders** · pytest **471 passed, 1 skipped** ·
`build_corpus.py --check` OK. Run in two memory-aware lanes; each component then had an independent
adversarial review (26 defects found and fixed).

| Component | Delivered | Review |
|---|---|---|
| `refrender_core` (B3/A) | In-tree D3D12 stand-in renderer (`refrender.exe`): strict settings schema + `--dump-settings-schema` (vi_tune's runtime contract), deterministic simulation and image (headless hash identical across processes, barrier models and cold PSO caches), GPU timestamps mapped to QPC, upload-heap frame ring, PSO cold mode, feature registry with the wave-3 XeSS/XeLL/XeFG/DirectStorage seams, PresentMon markers, `frames_inproc.csv` + `summary.json` | 7 defects fixed (incl. undefined behaviour on `--max-seconds inf`, and seam changes XeSS-FG needs) |
| `tune_core` (A) | Tuning engine: game manifests (`config/games/`), XML/JSON settings editing with byte-exact round trips, settings transactions through the undo journal, orchestrator with injected backends, OFAT/grid/halving planners, Hodges–Lehmann + exact intervals + Holm, learn-mode diffs, reports | 7 defects fixed (incl. a power-mode change applied without its dry-run preview, and silently dropped knobs) |
| `hw_probe_p1` | `hw_probe --only phase1`: capture privilege, telemetry sources, environment, procctl facts, and SM 6.10 checks by execution (`[WaveSize(32)]` honoured; `GroupSharedLimit` 49,152 B verified, 64 KiB rejected; `-denorm` modes) | 2 defects fixed |
| `b2_decoder` (B2) | RDNA2 decoder generated from AMD's ISA XML: all **1,453** gfx1030 corpus instructions decode exactly like llvm-objdump-18; 4,338 table rows agree with AMD's `isa_spec_manager`; hardened code-object/MessagePack parsing; fuzz tests | 10 defects fixed (incl. a crafted-file memory amplification) |
| integration | `isa_spec_manager` promoted (owner closed it in VS Code); THIRD_PARTY_NOTICES updated (PresentMon provider, AMD ISA tables, test-only oracle + tinyxml2); wave-2 notes for later waves in `docs/PHASE1_DESIGN.md`; RUNBOOK | — |

## Phase 1 wave 1 — COMPLETE ✅ (2026-12-10)

Integration evidence (clean `build/release`, `--clean-first`, 548 build steps): **0 compiler/linker
warnings** (only the known devenv MSVC-overlay notice) · **ctest: 71 tests, 0 failed** — the only
skip is `test_capture_live`, gated on OA-4 by design · **`check_must_run --wave W1 --cumulative
--gate OA-1`: 70 required, 70 passed, 0 offenders** · pytest **307 passed, 1 skipped** ·
`build_corpus.py --check` OK · `pm_subset_lock.py --check`: 58 files match. The wave was resumed
from the interrupted WIP (`wip/phase1-wave1`, now superseded by this commit) and run two components
at a time to keep the laptop usable; each component then had an independent adversarial review.

| Component | Delivered | Review |
|---|---|---|
| `capture` (A) | ETW frame-time capture built on a hash-locked PresentMon v2.6.1 subset (`vi_capture` lib + CLI), privilege probe, stale-session sweep, CSV/summary output. Gold replay of the 6 PresentMon ETLs reproduces the console CSVs (1,448 rows × 32 columns; re-check: 0 of 46,336 cells off by > 1e-4). Demo: `vi_capture --etl test_case_0.etl` → 357 records, 0 events lost. Live capture waits for OA-4 | 5 defects fixed (lock-guard bypass, tolerance hiding off-by-one-tick errors, `start()` exception safety, …) |
| `telemetry` (A) | Unelevated sampler: EMI energy, IGCL (Authenticode-checked `ControlLib.dll`, unit-checked items), PDH (GPU engines, CPU actual frequency), battery, effective power mode, environment fingerprint (HAGS, displays, Defender window); window summaries with validity rules; `vi_telemetry_probe` | 9 defects fixed (IGCL unit checks, sampler exception safety, PDH counter-path test, …) |
| `procctl` (A) | Limited-rights process control: tiered access (dangerous rights statically forbidden), apply/restore through the undo journal (journal-before-change, PID-reuse guard), direct launch with P-core default CPU sets, background shaper, read-only power-mode guard (set path opt-in), elevation policy, exit watcher | 5 defects fixed (incl. a test that opened every process on the machine) |
| `b1_patcher` (B) | Patch planner + x86-64 emitter (Zydis-cross-checked) + MASM CPU-state harness; RCP/RSQRT, SSE4a EXTRQ/INSERTQ, RDTSC/CPUID, MOVNTSD/SS replacements; `vi_recomp patch-plan` (demo: guest_dll → 11 sites, 6 trampolines). 20 replacement classes × 1000 random states: 0 mismatches. `mini_json` retired in favour of `vi::json::parse` | 4 defects fixed (planner host-feature rule, re-encoding round-trip, unmasked-MXCSR coverage, …) |
| integration | `THIRD_PARTY_NOTICES.md` (PresentMon, Zydis/Zycore — MIT); `test_capture_frames` added to W1; wave-1 notes for later waves in `docs/PHASE1_DESIGN.md`; RUNBOOK PresentMon-bump procedure | — |

Measured on this machine during wave 1 (details in the design's wave-1 notes): IGCL exposes 0
temperature sensors and 0 power domains; HAGS is enabled; **3 displays are attached** (60 Hz primary
+ two at 100 Hz, which explains Phase 0's 100 Hz DWM timing); a grandchild process inherits only
memory priority from its parent.

## Phase 1 wave 0 — COMPLETE ✅ (2026-12-09)

Integration evidence (clean `build/release`, `--clean-first`): **0 compiler/linker warnings** (304
build steps; the only "warning" line is the known devenv MSVC-overlay notice) · **ctest 42/42
passed** · **`check_must_run --wave W0`: 42 required, 42 passed, 0 offenders** · pytest **307
passed, 1 skipped** (symlink test) · `build_corpus.py --check`: OK (15 kernels, 0 dropped, ET_REL).
Each component had an independent adversarial review that fixed what it confirmed.

| Component | Delivered | Review |
|---|---|---|
| `p1_scaffold` | MASM enabled at root; 8 new `VI_BUILD_*` options + guarded component dirs; `cmake/ViShaders.cmake` (11 shader headers hash-identical to Phase 0); `vi_add_test` RUN_SERIAL/AGILITY/TIMEOUT/DEFINITIONS/INCLUDES/ENVIRONMENT; `vi_core`: strict RFC 8259 `json::parse` + `clone()`, CSV, SHA-256 (CNG), `fs` (known folders, data dir, atomic write), `UndoJournal`, frame stats moved from `gpu_ext`; per-process CPU sets/power throttling/priority/memory priority; caps `variable_groupshared_limits` (**49152 B** measured); `tools/ci/check_must_run.py` + `config/must_run.json` (W0–W5) | 6 defects fixed (incl. undo-journal append rollback, 1-column CSV row loss) |
| `vendor_intake` | PresentMon **v2.6.1** (`95d0312a`) re-cloned, the 2 `Tools/*.exe` deleted (OA-1), re-audit 0 HIGH, Defender clean, **promoted**; AMD ISA XML fetched trust-on-first-use (sha256 `82404f11…c082e2`, MIT / "AMD Public Use", 10 XMLs incl. RDNA2) via new `fetch_deps.py` `gpuopen` kind; v2.6.1-vs-dev diff in `security/DEPENDENCY_AUDIT.md` §5.2 | 8 defects fixed (e.g. a Defender-flagged artifact could still be pinned) |
| `b2_corpus` | 15 original OpenCL C kernels → gfx1030 wave32 code objects (WSL clang-18, ET_REL since no ld.lld-18), disassembly, notes, manifest; header-only C++ references + `test_gpu_corpus_refs`; deterministic `--build` (byte-identical twice) | 9 defects fixed |
| integration | Fixed `audit_repo.py promote` (redacted-path check; atomic rename with rollback, never copy+delete; path-free error text; repr-escaped path redaction) + 3 regression tests; registered the corpus reference self-test; docs | — |

Owner approvals given 2026-12-09 in this session: OA-0 (CONTINUE), OA-1 (delete the 2 binaries),
OA-2 (v2.6.1), OA-3 (TOFU fetch). Later waves must read **"Wave-0 integration notes"** at the top of
`docs/PHASE1_DESIGN.md` (PresentMon v2.6.1 API differences, corpus facts, `vi_core` semantics).

## Phase 0 — COMPLETE ✅

Clean release build of all components: **35/35 CTest targets pass, 0 compiler warnings (/W4)**;
Python suite **63 passed, 1 skipped** (symlink test needs Developer Mode). Every component also
passed an independent adversarial review (bugs found → fixed → re-tested).

| Component | Path | Status | Evidence |
|---|---|---|---|
| Toolchain (no admin) | `tools/devenv.py`, `config/deps.*` | ✅ | MSVC 14.51 + NuGet Windows SDK 10.0.28000 + venv CMake 4.5.1/Ninja 1.13.2; all deps hash+Authenticode+Defender verified |
| Toolchain integrity | `tools/security/toolchain_integrity.py` | ✅ (overlay active) | 1 corrupt installed MSVC header bridged by a verified project-local copy |
| Core | `src/core` | ✅ | JSON writer, thread-safe test framework (77 = all-skipped), QPC timer, logging |
| Runtime | `src/runtime` | ✅ 7 test exes | topology/CPU sets, CPUID host ISA, thread policy (CPU sets/QoS/MMCSS), lock-free job system, guest memory (placeholders, fixed views, code caves), CPU bench |
| GPU core | `src/gpu` | ✅ 5 test exes | D3D12 device (Agility 1.621 exe-local), full caps dump, UMA allocator + frame ring, build-time DXC shaders, PSO library cache, microbench; pixel-exact triangle test |
| GPU extensions | `src/gpu_ext` | ✅ 5 test exes | XeSS 3.0.2 SR/FG/XeLL probe, DirectStorage 1.4 (GDeflate+Zstd codec roundtrip), DXCore NPU, flip-model frame-pacing harness |
| Recompiler | `src/recompiler`, `vi_recomp.exe` | ✅ 9 test exes + 7 CLI tests | ELF64/PE32+ loaders (fuzzed), Zydis decoder, CFG + jump tables, AMD-only/hazard compat scanner, SSE4a EXTRQ/INSERTQ VEH emulation verified on this Intel CPU, x86-64→C++ lifter with differential tests (455 real ntdll functions lifted on 2026-12-09, 7 diff-tested with 0 mismatches; OS-build dependent — re-measured in wave 1: 266 of 2,430 export roots, identical between wave-0 and wave-1 builds) |
| Hardware probe | `tools/hw_probe` | ✅ | `config/hardware_profile.json` → `docs/HARDWARE_PROFILE.md` |
| Ingestion & security tools | `tools/ingest_dump`, `tools/ingest_ref_docs`, `security/audit_repo.py` | ✅ | pytest suite; provenance gate refuses confidential SDK docs |
| Reference library | `third_party/_quarantine` (24 repos), `docs/vendor` (4 PDFs) | ✅ audited | `security/DEPENDENCY_AUDIT.md` §4, `docs/KNOWLEDGE_INDEX.md` |

## Key measured facts (full table: `docs/HARDWARE_PROFILE.md`)

- Arc 140V: FL 12_2, **SM 6.10 verified by execution** (Agility 1.621; the OS runtime alone reports 6.8),
  UMA=1, **CacheCoherentUMA=0** → GPU-upload-heap zero-copy with write-combined CPU writes.
- GPU microbench (AC, Best performance): FP32 FMA **2.54 TFLOPS best** (theoretical ≈3.99);
  compute copy **47 GB/s** (94 GB/s read+write traffic vs 136.5 theoretical); copy engine 37 GB/s.
- XeSS-SR optimal inputs for 1920×1200: Ultra Perf 640×400 · Perf 835×522 · Balanced 960×600 (2.0×) · …
- CPU: P-cores LP0–3 (12 MB L3), LP-E LP4–7 (4 MB L2, no L3). Core-to-core one-way: P↔P 118 ns,
  P↔E 190 ns, E↔E 50 ns. 8-thread read bandwidth 57 GB/s.

## Open issues / owner actions

1. ~~Visual Studio repair~~ — **resolved 2026-12-10 by the owner**: the corrupt MSVC header was
   replaced with the SHA-256-verified official copy; `toolchain_integrity.py` → 303 identical,
   0 corrupt; the overlay is retired. VS repair itself still fails on the test-tools package
   (installer `OverflowException`, see `security/DEPENDENCY_AUDIT.md` §2). Precautions still open:
   Defender full scan and Windows Memory Diagnostic.
2. ~~Graphics Tools~~ — **done 2026-12-10 (OA-5)**: the D3D12 debug layer and GPU-based validation
   work; GPU tests now fail on any validation error.
3. Optional: **PIX + PresentMon** (`winget install --id Microsoft.PIX -e`, `--id Intel.PresentMon.Console -e`).
4. ~~ETW capture privilege~~ — **done 2026-12-10 (OA-4)**: the account is in *Performance Log
   Users*; live capture runs unelevated.
5. **Investigate:** single-thread AVX2 FMA measured 47 GFLOPS on a P-core vs 84 on an LP-E core —
   P-core likely clock-limited during the probe (memory load was 95%); re-run `hw_probe` with apps closed.
6. Before public release: license, neutral rename, history sweep, CI (checklist in `docs/SCOPE_AND_LEGAL.md`).
7. ~~Promote `isa_spec_manager`~~ — **done 2026-12-10** (owner closed the repo in VS Code).

## Phase 1 design — COMPLETE ✅ (waves 0–4 implemented; wave 5 = the campaign script)

**`docs/PHASE1_DESIGN.md`** (machine-readable: `docs/research/2026-12-09_phase1_design.json`):
6 sourced research topics → design draft → independent adversarial critique (7 blocking issues,
12 unverified API usages, 18 missing pieces, 8 wave conflicts) → revised design with every blocking
issue addressed. 18 components, ~42k estimated lines, 6 waves:

| Wave | Components | Entry gates |
|---|---|---|
| 0 | `p1_scaffold`, `vendor_intake`, `b2_corpus` | OA-0 (owner says CONTINUE), OA-2, OA-8 |
| 1 | `capture`, `telemetry`, `procctl`, `b1_patcher` | OA-1 (PresentMon promote) for `capture` |
| 2 | `refrender_core`, `tune_core`, `b2_decoder`, `hw_probe_p1` | OA-3 (AMD ISA XML) for `b2_decoder`; OA-5 recommended |
| 3 | `tune_cli`, `refrender_features`, `b2_ir`, `b1_bridge` | — |
| 4 | `a_validation`, `b2_backend` | OA-4 (Performance Log Users) |
| 5 | `campaign` (incl. optional GTA V Enhanced rehearsal) | OA-6 (quiet machine), OA-4, OA-7 (GTA V owned) |

Owner decisions (details in the design, §4): OA-0/1/2/3 answered in wave 0; **OA-4** (Performance
Log Users) and **OA-5** (Graphics Tools) done 2026-12-10. Still open: **OA-6** quiet machine — the
owner keeps work apps open, so the campaign is a one-command script the owner starts when the laptop
can be left alone · **OA-7** GTA V Enhanced is owned but not installed (optional rehearsal) ·
**OA-11** power-mode changes and background shaping stay OFF unless opted in per sweep after a
dry-run diff.

## Phase 1 research — 6 of 6 topics done

Digest: `docs/research/PHASE1_RESEARCH_DIGEST.md` · full sourced findings (197):
`docs/research/2026-12-09_phase1_research.json`. Headlines:

- Frame-time capture: vendor PresentMon's MIT `PresentData` ETW library; Performance Log Users is enough.
- Telemetry without admin: Intel IGCL power/energy telemetry works unelevated (measured); PDH gives
  GPU engine utilization and CPU *Actual Frequency* per core.
- Process control: only limited-rights knobs (CPU sets, priority, QoS) — anti-cheat-safe; GTA V
  Story Mode supports `-nobattleye` (TU 1.69).
- Track B2: **official Windows LLVM builds lack the AMDGPU target**, but **WSL2 Ubuntu already has
  clang-18/llvm-18 with `amdgcn`** (verified 2026-12-09: OpenCL → gfx1030 code object + disassembly,
  no sudo needed). Use `__builtin_amdgcn_workitem_id_x()` / `__builtin_amdgcn_workgroup_id_x()`
  instead of `get_global_id()` with `-nogpulib` (otherwise it compiles to an unresolved library
  call). Command: `clang-18 -x cl -cl-std=CL2.0 -target amdgcn-amd-amdhsa -mcpu=gfx1030 -nogpulib -O3 -c k.cl`
  then `llvm-objdump-18 -d --mcpu=gfx1030`. AMD ISA XML licence: MIT, "AMD Public Use" (verified first-hand in wave 0).
- GTA V rehearsal (28 findings): one generic, data-driven game adapter (`config/games/<id>.json`
  manifests) so GTA VI needs a new manifest, not new code. Settings live in
  `Documents\Rockstar Games\<folder>\settings.xml` (resolve Documents via `SHGetKnownFolderPath`
  — OneDrive redirection); `pc_settings.bin`/`cfg.dat` are backup-only. Launch only through the
  platform launcher, never with process handles on the game; Story Mode may use `-nobattleye`.
  No unsourced constants are shipped — learn mode fills the rest once the game is installed.

## Next — what `CONTINUE` does

**Owner decision (2026-12-10): finish everything that can be done now, then park the project until
GTA VI's official PC release.** Remaining, in order (a `CONTINUE` resumes from the first unfinished
item):

1. **Campaign script** (wave 5): one command that runs the design's measurements M1–M8 and M10 on
   the stand-in renderer and writes `docs/measurements/`. The owner keeps work apps (VS Code, Edge,
   Teams) open even overnight, so no quiet-machine run happens now: the owner starts the script when
   the laptop can be left alone for about an hour; a run taken with apps open is labelled *not
   quiet* and is never published as a result. M9 (GTA V rehearsal) stays optional (OA-7).
2. **Cleanup pass** over the whole codebase (behaviour-preserving; full gates green, 0 warnings) and
   the code-side rename to studious-palm-tree.
3. **Docs pass**: organize, remove obsolete files, rename to studious-palm-tree, write
   `docs/GTA6_PC_RELEASE_PLAYBOOK.md`; then the final push and the project is parked.

Each step follows design rule R8: implement → independent adversarial review → integrate (clean
`build/release`, 0 warnings, full ctest + JUnit, `check_must_run --cumulative` with every gate,
pytest, corpus check) → update STATE.md → commit + push. Track A = `vi_tune` (capture, telemetry,
process policy, sweeps, optimizer, reports; validated on the in-tree stand-in renderer, then GTA V
Enhanced if installed, then GTA VI's official PC release). Track B = x86-64 patcher and ISA bridge,
RDNA2 decoder → IR → interpreter → HLSL/DXIL backend, D3D12 stand-in renderer.
