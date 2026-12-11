# STATE — read this first

_Last updated: 2026-12-11. Status and evidence log of **studious-palm-tree** (working title VI-NATIVE
until 2026-12-10). The file is frozen while the project is parked: later work adds a new dated
section and does not rewrite the frozen ones._

## Status: parked until GTA VI's official PC release

**Parked on 2026-12-11** (commit `2870283`; its self-audit is recorded in the next commit) and
**made public the same day** after the pre-release checklist (evidence log, "Public release").
Nothing here targets GTA VI before Rockstar releases it on PC (no PC version had been announced
when the project was parked; see `docs/SCOPE_AND_LEGAL.md`).

**Built and tested** (Phase 0 and Phase 1 waves 0–4; evidence log below):

- **Track A — `vi_tune`:** ETW frame-time capture on a hash-locked PresentMon v2.6.1 subset;
  unelevated telemetry (EMI energy, IGCL, PDH, battery, power mode); limited-rights process control
  that journals every change before applying it; a tuning engine (game manifests, settings
  transactions, OFAT/grid/halving plans, Hodges–Lehmann intervals with Holm correction, learn mode,
  reports); the `vi_tune` CLI; and an in-tree D3D12 stand-in renderer (`refrender`) with XeSS-SR,
  XeSS-FG, XeLL and DirectStorage. A full `vi_tune` sweep over live ETW capture is part of the test
  suite (`tune_e2e_etw`).
- **Track B — console-translation study:** x86-64 loaders, decoder, CFG, lifter, a patcher for
  AMD-only instructions and a PE32+ ISA bridge; an RDNA2 decoder generated from AMD's ISA XML →
  SSA IR → interpreter → HLSL/DXIL backend whose output matches the interpreter bit for bit on the
  Arc 140V for all 15 corpus kernels.
- **Last full gate run:**
  2026-12-11, on the parking commit: clean release build (1,015 steps, 0 compiler or linker
  warnings); CTest 139 of 139 passed, 0 skipped; must-run gate W4 cumulative with OA-1, OA-3, OA-4
  and OA-5: 137 of 137; pytest 541 passed, 1 skipped (the symlink case needs Developer Mode); gfx1030
  corpus and PresentMon subset checks OK. Row "Cleanup and fix round" of the evidence log.

**Deliberately left:**

1. **Quiet-machine measurement campaign** (design wave 5, owner gate OA-6). The owner keeps work
   apps open even overnight, so the campaign is one command the owner starts when the laptop can be
   left alone for about an hour: `.venv/Scripts/python.exe -I tools/campaign/run_campaign.py`
   (procedure in `RUNBOOK.md`). It re-runs the hardware probe (M1, which also settles the FMA
   anomaly), measures capture and telemetry overhead (M2, M3), the null-workload noise floor (M4),
   whether ETW sees XeSS frame-generation frames (M5), which GPU energy source tracks load (M6), the
   procctl questions (M7), present modes (M8) and a first stand-in sweep (M10); M9, the GTA V
   rehearsal, stays manual. Output format: `docs/measurements/README.md`. A run taken with apps open is labelled *not quiet*
   and is never published as a result.
2. **GTA V Enhanced rehearsal** — optional (OA-7): the game is owned but not installed.
3. **GTA VI on release day** — a new manifest in `config/games/` (start from `_template.json`),
   learn mode while the owner changes options in the game, then a sweep. Steps:
   `docs/GTA6_PC_RELEASE_PLAYBOOK.md`.

## How to resume (the `CONTINUE` contract)

After the park, `CONTINUE` means "prepare and run the release-day plan", not new feature work. It
does the following in order and reports to the owner after each step:

1. **Read** this file, `README.md`, `docs/GTA6_PC_RELEASE_PLAYBOOK.md` and `RUNBOOK.md`. Scope:
   `docs/SCOPE_AND_LEGAL.md` — an official PC release, a legitimately owned copy, tuned from
   outside the game process. Sweeps are single-player only (`docs/GTA6_PC_RELEASE_PLAYBOOK.md` §0).
2. **Re-establish the baseline.** Windows, the Intel driver and the toolchain may have changed.
   Rebuild `build/release` from clean and run every gate in `RUNBOOK.md` §2 (0 warnings, full
   ctest with JUnit, the must-run gate with every granted owner gate, pytest, corpus and
   PresentMon-subset checks). The must-run gate and the machine check:

   ```bash
   .venv/Scripts/python.exe -I tools/ci/check_must_run.py --junit build/release/junit_final.xml \
     --wave W4 --cumulative --gate OA-1 --gate OA-3 --gate OA-4 --gate OA-5
   build/release/bin/vi_tune.exe doctor
   ```

   `doctor` reports capture privilege, elevation, AC power, power mode, HAGS, displays, the WSL VM,
   Defender activity, OneDrive, pending undo-journal entries, other ETW capture sessions, Graphics
   Tools, the PresentMon subset, the AMD ISA XML, the stand-in renderer and the game manifests.
   After a driver update, re-run `hw_probe` and re-test the Intel shader-compiler miscompile (both
   commands in `RUNBOOK.md`).
3. **Measure the machine** if no quiet campaign result exists yet (item 1 above).
4. **GTA VI:** follow `docs/GTA6_PC_RELEASE_PLAYBOOK.md` from its first unfinished step. A new game
   needs a manifest, not new code; if code must change, step 5 applies.
5. **Every code change** follows design rule R8: implement → independent adversarial review →
   integrate (the gates of step 2) → update `STATE.md` → commit. Push only when the owner asks
   (`CLAUDE.md`). Power-mode changes and background shaping stay off unless the owner opts in per
   sweep after reading the dry-run diff (OA-11).

## Evidence log

Every milestone was integrated from a clean `build/release` (`--clean-first`) unless noted, and
every component was implemented, then independently and adversarially reviewed, then integrated.
The integration notes that later work must read are at the top of `docs/PHASE1_DESIGN.md`.

| Milestone | Commit | Build | ctest | Must-run gate | pytest | Other checks |
|---|---|---|---|---|---|---|
| Phase 0 (2026-12-09) | `fb49104` | 0 warnings (/W4) | 35/35 | — | 63 passed, 1 skipped | — |
| Wave 0 (2026-12-09) | `645cc96` | 304 steps, 0 warnings | 42/42 | `--wave W0`: 42/42, 0 offenders | 307 passed, 1 skipped | corpus OK (15 kernels, 0 dropped, ET_REL) |
| Wave 1 (2026-12-10) | `c2857fb` | 548 steps, 0 warnings | 71, 0 failed | `--wave W1 --cumulative --gate OA-1`: 70/70, 0 offenders | 307 passed, 1 skipped | corpus OK; PresentMon subset: 58 files match |
| Wave 2 (2026-12-10) | `b736c63` | 770 steps, 0 warnings | 97, 0 failed | `--wave W2 --cumulative --gate OA-1 --gate OA-3`: 96/96, 0 offenders | 471 passed, 1 skipped | corpus OK |
| Waves 3–4 (2026-12-11) | `0bb6873` | 1,013 steps, 0 warnings | 139, 0 failed, 0 skipped | `--wave W4 --cumulative --gate OA-1 --gate OA-3 --gate OA-4 --gate OA-5`: 137/137, 0 offenders | 471 passed, 1 skipped | corpus OK; PresentMon subset: 58 files match |
| Rename (2026-12-11) | `3040149` | incremental, 0 warnings | 138/138 (`tune_e2e_etw` excluded, unaffected) | — | 471 passed, 1 skipped | — |
| Cleanup and fix round (2026-12-11) | `2870283` (parking) | 1,015 steps, 0 warnings (clean); incremental rebuild after the last test fix, 0 warnings | 139, 0 failed, 0 skipped | `--wave W4 --cumulative --gate OA-1 --gate OA-3 --gate OA-4 --gate OA-5`: 137/137, 0 offenders | 541 passed, 1 skipped | corpus OK; PresentMon subset: 58 files match |

"0 warnings" counts compiler and linker warnings (Phase 0 recorded compiler warnings only); in
waves 0–1 the only line containing "warning" was the devenv MSVC-overlay notice (the overlay was
retired on 2026-12-10). The single skipped pytest case is the symlink test, which needs Developer
Mode.

### Public release (2026-12-11)

The pre-release checklist in `docs/SCOPE_AND_LEGAL.md`, closed with the owner's decisions:

- **History read:** pattern scans over `git log --all -p` and a full read of everything that
  exists only in history (4 deleted files, 2,992 removed lines, the 320 lines unique to the
  unmerged wave-1 WIP commit): no secrets, personal data, machine identifiers, vendor documents or
  SDK binaries. Two notes in `docs/research/2026-12-09_reference_audit.json` named a third-party
  repository owner and an owner's employer; removed from the current tree (the history keeps them).
- **Branch `wip/phase1-wave1`:** deleted locally and on the remote (superseded by `c2857fb`).
- **CI:** none, by decision; the local gate runs in this log are the evidence.
- **Quiet-machine campaign (OA-6):** left for later. The *not quiet* trial output in the
  git-ignored `runs/` was deleted.
- **Self-audit re-run** on `19b099c`: the only new findings are in the committed report of the
  previous run, which quotes every flagged line; all other files match the run on `2870283`
  (`docs/SCOPE_AND_LEGAL.md`, self-audit item).
- **GitHub:** description and 18 topics set, Wiki and Projects turned off, made public after
  `19b099c` was pushed. Checked logged out: the Apache-2.0 licence and "Cite this repository"
  show, and `main` is the only branch.

### Finalization (2026-12-11)

- **Code-side rename** (`3040149`): per-user data directory `%LOCALAPPDATA%\studious-palm-tree`
  (override: `VI_DATA_DIR`, formerly `VI_NATIVE_DATA_DIR`), CMake project name, window titles,
  User-Agent strings and the hardware-profile schema ids (`studious-palm-tree/hardware_profile/1`).
  The internal `vi_` prefix and the `vi_tune` CLI keep their names.
- **Cleanup pass** over `src/`, `tools/` and `tests/`, behaviour-preserving, in four lanes
  (foundation libraries, Track A app, Track B, Python tools), each independently reviewed (all
  four: pass after fixes; 24 review findings, all minor or nit, 17 fixed in review and the rest left
  with a reason). It removed history narration, stale or wrong comments, dead code and unused
  includes, merged small duplicated helpers (UTF-8 conversion, handle wrapper, medians, executable
  directory), named magic numbers, and sourced hardware numbers or marked them *(unverified)*. Flags, exit
  codes and JSON keys are unchanged; Python `--help` output, goldens and the generated DXIL stayed
  byte-identical. One real
  test bug was fixed: `test_gpu_uma`'s ring-reuse case asserted an offset that depends on GPU
  timing; it now derives the expected offset from the ring's state.
- **Campaign script** (design wave 5): `tools/campaign/run_campaign.py` with `campaign_lib/` and
  `cpuset_probe.py` (stdlib only), 24 pytest cases with injected runners in
  `tests/python/test_campaign.py`, output format in `docs/measurements/README.md`. The independent
  review found 14 issues and fixed 13, including two major ones: the publish gate's staleness check
  compared every binary with the newest source of the whole tree (now per tool), and M6's
  correlation rule could never pass with repeated load levels (now strictly rising per-level
  medians). Only `--quick` smoke runs have run on this machine, with work apps open (NOT QUIET,
  nothing published); full mode, `--allow-power-mode` and a real console Ctrl+C have not.
- **Fix round** (each fix with a test, independently reviewed):
  - `vi_tune`: learn mode gives each settings file exactly one role (a known file keeps its role; a
    role that names another file is refused and asked again). `sweep --resume` refuses with exit 2
    when the driver, HAGS or refresh rate changed since the sweep started (`environment_at_start` in
    `vi_tune_sweep.json`; an older state file resumes with a warning). `games show`, `run` and each
    run's `summary.json` (`benchmark_window`) show the ETW frame window. The PresentMon fix-it text
    names the real promotion procedure, `plan --help` says it is always a dry run, and the stale
    OA-5 note left `report.json` (golden updated).
  - Python tools: the campaign never starts `wsl.exe` (`host_inventory.py --no-wsl`). `fetch_deps`'
    Authenticode check passes the path through the environment, drops an inherited PowerShell 7
    module path whatever its case, and fails closed; a missing GitHub release asset is a named error.
    `toolchain_integrity` gives one-line errors and keeps package members and the package version
    inside `third_party/msvc_headers/`. Audit reports, logs and console output redact the audited
    directory and the user profile. Defender exit 2 is reported as "threat or scan error".
  - `vi::fs::atomic_write` retries `ReplaceFileW` for about 2 s while another process holds the
    target without delete sharing (`ERROR_SHARING_VIOLATION`, `ERROR_UNABLE_TO_REMOVE_REPLACED`).
    That was the cause of the intermittent `test_tune_settings_txn` failure (3 of 25 looped runs
    before, 0 of 25 after) and of the new learn tests failing 9 of 40.
  - The final clean gate run caught one more timing-dependent assertion: `test_runtime_job_system`'s
    `job_queue_full_backpressure` expected a 4-slot queue to overflow, which depends on how fast the
    workers drain. It now holds the only worker of each pool with a blocking job and checks the exact
    count that runs inline (288 of 300); 30 of 30 looped runs passed.
  - Reviews: 16 findings (3 major, 3 minor, 10 nit); 12 fixed or documented, 1 a confirmation that
    needed no change. Left as is: the `test_settings_txn` failure diagnostics (kept on purpose), the
    untested `benchmark_window: null` of a timed-window title, and `sweep --resume` refusing an
    already complete sweep after an environment change (`vi_tune report DIR` still works).
- **Docs pass:** documentation reorganized as mapped in `README.md`; `docs/ROADMAP.md` (the
  obsolete Phase 0 roadmap) deleted, its still-relevant items moved to the "Future work" section of
  `docs/ARCHITECTURE.md`; new `docs/GTA6_PC_RELEASE_PLAYBOOK.md`.

### Phase 1 waves 3–4 — COMPLETE ✅ (2026-12-11)

All owner gates were active (Performance Log Users and Graphics Tools after the owner's reboot), so
the four OA-4 integration tests ran live: `capture_oracle`, `capture_oracle_fg`,
`procctl_self_vs_external` and `tune_e2e_etw` (the last alone ≈ 640 s). The first all-gates
integration run failed 3 live-ETW tests (`test_capture_live`, `capture_oracle`, `tune_e2e_etw`);
their root cause was fixed and reviewed again (below). Six components, 27 review defects fixed.

| Component | Delivered | Review |
|---|---|---|
| `tune_cli` (A) | `vi_tune.exe`: `doctor`, `games list/show`, `plan`, `run`, `sweep` (resumable), `report`, `recover` (with a reviewed discard path), `learn`; restorers registered before any restore; default DisplayLatency p99 limit (4 refresh periods) for smoothness sweeps over frame-generation/latency knobs; Ctrl+C finishes the current run | 5 defects fixed (Ctrl+C reached the launched title and a broken run was journaled; power count could show 0 candidates; …) |
| `refrender_features` (B3/A) | XeSS-SR upscaler, XeSS-FG proxy swap chain, XeLL latency hook, DirectStorage streamer with every byte verified; SDK DLLs loaded at run time, availability listed in the schema (unavailable → exit 5) | 5 defects fixed (incl. DirectStorage `drain()` returning with requests in flight) |
| `b2_ir` (B2) | SSA IR from the decoder (CFG, typed values, explicit EXEC predication, uniformity), semantics table for the 86 corpus opcodes with ISA-guide page citations, passes, deterministic interpreter: 15 kernels × 3 seeds match the C++ references | 4 defects fixed (incl. a stack overflow when the first instruction is a loop target) |
| `b1_bridge` (B1) | `vi_isa_bridge`: loads a PE32+ guest into one reservation (preferred base or rebased), HLE/allow-list/fail-loud import stubs, patched AMD-only instructions with per-boundary unwind data (14 trampolines, 262 boundaries), SEH across guest frames | 5 defects fixed (double VEH teardown, ignored `RELOCS_STRIPPED`, …) |
| `a_validation` (A) | 4 integration tests: ETW capture vs the renderer's own frame log (with and without frame generation), procctl self-applied vs external policy, full `vi_tune` sweep over live ETW | 4 defects fixed (an assertion that could never fail, …) |
| `b2_backend` (B2) | IR → HLSL compute shader (`[WaveSize(32)]`) → DXIL (pinned DXC) → Arc 140V: every corpus kernel matches the interpreter and the C++ references bit for bit; the integration-fix review ran the 22 `gpu_xlat` tests twice with the D3D12 debug layer and GPU-based validation on, all passed (plain ctest runs them without validation) | 4 defects fixed in review; integration fixes below |

Integration fixes (two fix lanes, capture + XeLL and `b2_backend`, each independently reviewed:
pass after fixes, comment corrections only):

- **Live capture lost the last frames.** PresentData releases a completed present only once later
  events arrive (DWM flip-frame-type and frame-id deferrals; three displays here), so up to ~2 s of
  presents were dropped at stop. Fixed with an end-of-trace release of completed presents,
  refrender post-roll frames plus a wait for the last present, and windows selected by frame id
  (`benchmark.window`).
- **`b2_backend`:** barriers moved out of the wave-uniform dispatcher into one group-uniform
  scheduling loop; DXC runs at `-O3` again — the earlier `-Od` hid an **Intel driver-compiler
  miscompile** (UMD 32.0.101.8860), now worked around by salted loop-carried writes; a documented
  NaN-bit rule shared by interpreter and GPU; LDS sync points (D3D has no wave memory scope).
- **XeLL:** report attribution fixes the 1-in-24 flake (libxell sometimes mislabels a report).

Root-cause citations and the driver-bug re-test command: wave-3/4 notes in `docs/PHASE1_DESIGN.md`.

### Phase 1 wave 2 — COMPLETE ✅ (2026-12-10)

ctest skipped only `test_capture_live` (OA-4) and `test_refrender_gbv` (OA-5), both gated by
design. Run in two memory-aware lanes; 26 review defects found and fixed.

| Component | Delivered | Review |
|---|---|---|
| `refrender_core` (B3/A) | In-tree D3D12 stand-in renderer (`refrender.exe`): strict settings schema + `--dump-settings-schema` (vi_tune's runtime contract), deterministic simulation and image (headless hash identical across processes, barrier models and cold PSO caches), GPU timestamps mapped to QPC, upload-heap frame ring, PSO cold mode, feature registry with the wave-3 XeSS/XeLL/XeFG/DirectStorage seams, PresentMon markers, `frames_inproc.csv` + `summary.json` | 7 defects fixed (incl. undefined behaviour on `--max-seconds inf`, and seam changes XeSS-FG needs) |
| `tune_core` (A) | Tuning engine: game manifests (`config/games/`), XML/JSON settings editing with byte-exact round trips, settings transactions through the undo journal, orchestrator with injected backends, OFAT/grid/halving planners, Hodges–Lehmann + exact intervals + Holm, learn-mode diffs, reports | 7 defects fixed (incl. a power-mode change applied without its dry-run preview, and silently dropped knobs) |
| `hw_probe_p1` | `hw_probe --only phase1`: capture privilege, telemetry sources, environment, procctl facts, and SM 6.10 checks by execution (`[WaveSize(32)]` honoured; `GroupSharedLimit` 49,152 B verified, 64 KiB rejected; `-denorm` modes) | 2 defects fixed |
| `b2_decoder` (B2) | RDNA2 decoder generated from AMD's ISA XML: all **1,453** gfx1030 corpus instructions decode exactly like llvm-objdump-18; 4,338 table rows agree with AMD's `isa_spec_manager`; hardened code-object/MessagePack parsing; fuzz tests | 10 defects fixed (incl. a crafted-file memory amplification) |
| integration | `isa_spec_manager` promoted (owner closed it in VS Code); `THIRD_PARTY_NOTICES.md` updated (PresentMon provider, AMD ISA tables, test-only oracle + tinyxml2); wave-2 notes in `docs/PHASE1_DESIGN.md`; RUNBOOK | — |

### Phase 1 wave 1 — COMPLETE ✅ (2026-12-10)

The only ctest skip was `test_capture_live`, gated on OA-4 by design. The wave was resumed from the
interrupted WIP (branch `wip/phase1-wave1`, superseded by commit `c2857fb`) and run two components
at a time to keep the laptop usable; 23 review defects fixed.

| Component | Delivered | Review |
|---|---|---|
| `capture` (A) | ETW frame-time capture built on a hash-locked PresentMon v2.6.1 subset (`vi_capture` lib + CLI), privilege probe, stale-session sweep, CSV/summary output. Gold replay of the 6 PresentMon ETLs reproduces the console CSVs (1,448 rows × 32 columns; re-check: 0 of 46,336 cells off by > 1e-4). Demo: `vi_capture --etl test_case_0.etl` → 357 records, 0 events lost | 5 defects fixed (lock-guard bypass, tolerance hiding off-by-one-tick errors, `start()` exception safety, …) |
| `telemetry` (A) | Unelevated sampler: EMI energy, IGCL (Authenticode-checked `ControlLib.dll`, unit-checked items), PDH (GPU engines, CPU actual frequency), battery, effective power mode, environment fingerprint (HAGS, displays, Defender window); window summaries with validity rules; `vi_telemetry_probe` | 9 defects fixed (IGCL unit checks, sampler exception safety, PDH counter-path test, …) |
| `procctl` (A) | Limited-rights process control: tiered access (dangerous rights statically forbidden), apply/restore through the undo journal (journal-before-change, PID-reuse guard), direct launch with P-core default CPU sets, background shaper, read-only power-mode guard (set path opt-in), elevation policy, exit watcher | 5 defects fixed (incl. a test that opened every process on the machine) |
| `b1_patcher` (B) | Patch planner + x86-64 emitter (Zydis-cross-checked) + MASM CPU-state harness; RCP/RSQRT, SSE4a EXTRQ/INSERTQ, RDTSC/CPUID, MOVNTSD/SS replacements; `vi_recomp patch-plan` (demo: guest_dll → 11 sites, 6 trampolines). 20 replacement classes × 1000 random states: 0 mismatches. `mini_json` retired in favour of `vi::json::parse` | 4 defects fixed (planner host-feature rule, re-encoding round-trip, unmasked-MXCSR coverage, …) |
| integration | `THIRD_PARTY_NOTICES.md` (PresentMon, Zydis/Zycore — MIT); `test_capture_frames` added to W1; wave-1 notes in `docs/PHASE1_DESIGN.md`; RUNBOOK PresentMon-bump procedure | — |

### Phase 1 wave 0 — COMPLETE ✅ (2026-12-09)

Owner approvals given 2026-12-09: OA-0 (CONTINUE), OA-1 (delete the 2 PresentMon binaries), OA-2
(PresentMon v2.6.1), OA-3 (trust-on-first-use fetch of the AMD ISA XML). 23 review defects fixed.

| Component | Delivered | Review |
|---|---|---|
| `p1_scaffold` | MASM enabled at root; 8 new `VI_BUILD_*` options + guarded component dirs; `cmake/ViShaders.cmake` (11 shader headers hash-identical to Phase 0); `vi_add_test` RUN_SERIAL/AGILITY/TIMEOUT/DEFINITIONS/INCLUDES/ENVIRONMENT; `vi_core`: strict RFC 8259 `json::parse` + `clone()`, CSV, SHA-256 (CNG), `fs` (known folders, data dir, atomic write), `UndoJournal`, frame stats moved from `gpu_ext`; per-process CPU sets/power throttling/priority/memory priority; caps `variable_groupshared_limits` (**49152 B** measured); `tools/ci/check_must_run.py` + `config/must_run.json` (W0–W5) | 6 defects fixed (incl. undo-journal append rollback, 1-column CSV row loss) |
| `vendor_intake` | PresentMon **v2.6.1** (`95d0312a`) re-cloned, the 2 `Tools/*.exe` deleted (OA-1), re-audit 0 HIGH, Defender clean, **promoted**; AMD ISA XML fetched trust-on-first-use (sha256 `82404f11…c082e2`, MIT / "AMD Public Use", 10 XMLs incl. RDNA2) via new `fetch_deps.py` `gpuopen` kind; v2.6.1-vs-dev diff in `security/DEPENDENCY_AUDIT.md` §5.2 | 8 defects fixed (e.g. a Defender-flagged artifact could still be pinned) |
| `b2_corpus` | 15 original OpenCL C kernels → gfx1030 wave32 code objects (WSL clang-18, ET_REL since no ld.lld-18), disassembly, notes, manifest; header-only C++ references + `test_gpu_corpus_refs`; deterministic `--build` (byte-identical twice) | 9 defects fixed |
| integration | Fixed `audit_repo.py promote` (redacted-path check; atomic rename with rollback, never copy+delete; path-free error text; repr-escaped path redaction) + 3 regression tests; registered the corpus reference self-test; docs | — |

### Phase 1 design and research — COMPLETE ✅ (2026-12-09)

**Design** (`docs/PHASE1_DESIGN.md`; machine-readable: `docs/research/2026-12-09_phase1_design.json`):
6 sourced research topics → design draft → independent adversarial critique (7 blocking issues, 12
unverified API usages, 18 missing pieces, 8 wave conflicts) → revised design with every blocking
issue addressed. 18 components, ~42k estimated lines, 6 waves:

| Wave | Components | Entry gates |
|---|---|---|
| 0 | `p1_scaffold`, `vendor_intake`, `b2_corpus` | OA-0 (owner says CONTINUE), OA-2, OA-8 |
| 1 | `capture`, `telemetry`, `procctl`, `b1_patcher` | OA-1 (PresentMon promote) for `capture` |
| 2 | `refrender_core`, `tune_core`, `b2_decoder`, `hw_probe_p1` | OA-3 (AMD ISA XML) for `b2_decoder`; OA-5 recommended |
| 3 | `tune_cli`, `refrender_features`, `b2_ir`, `b1_bridge` | — |
| 4 | `a_validation`, `b2_backend` | OA-4 (Performance Log Users) |
| 5 | `campaign` (incl. optional GTA V Enhanced rehearsal) | OA-6 (quiet machine), OA-4, OA-7 (GTA V owned) |

**Research** (6 of 6 topics; digest `docs/research/PHASE1_RESEARCH_DIGEST.md`; 197 sourced findings
in `docs/research/2026-12-09_phase1_research.json`). Headlines:

- Frame-time capture: vendor PresentMon's MIT `PresentData` ETW library; Performance Log Users is
  enough.
- Telemetry without admin: Intel IGCL power/energy telemetry works unelevated (measured); PDH gives
  GPU engine utilization and CPU *Actual Frequency* per core.
- Process control: only limited-rights knobs (CPU sets, priority, QoS) — anti-cheat-safe; GTA V
  Story Mode supports `-nobattleye` (TU 1.69).
- Track B2: **official Windows LLVM builds lack the AMDGPU target**, but **WSL2 Ubuntu already has
  clang-18/llvm-18 with `amdgcn`** (verified 2026-12-09: OpenCL → gfx1030 code object +
  disassembly, no sudo needed). Use `__builtin_amdgcn_workitem_id_x()` /
  `__builtin_amdgcn_workgroup_id_x()` instead of `get_global_id()` with `-nogpulib` (otherwise it
  compiles to an unresolved library call). Command:
  `clang-18 -x cl -cl-std=CL2.0 -target amdgcn-amd-amdhsa -mcpu=gfx1030 -nogpulib -O3 -c k.cl`
  then `llvm-objdump-18 -d --mcpu=gfx1030`. AMD ISA XML licence: MIT, "AMD Public Use" (verified
  first-hand in wave 0).
- GTA V rehearsal (28 findings): one generic, data-driven game adapter (`config/games/<id>.json`
  manifests) so GTA VI needs a new manifest, not new code. Settings live in
  `Documents\Rockstar Games\<folder>\settings.xml` (resolve Documents via `SHGetKnownFolderPath` —
  OneDrive redirection); `pc_settings.bin`/`cfg.dat` are backup-only. Launch only through the
  platform launcher, never with process handles on the game; Story Mode may use `-nobattleye`. No
  unsourced constants are shipped — learn mode fills the rest once the game is installed.

### Phase 0 — COMPLETE ✅ (2026-12-09)

Clean release build of all components: **35/35 CTest targets pass, 0 compiler warnings (/W4)**;
Python suite **63 passed, 1 skipped**. Every component passed an independent adversarial review
(bugs found → fixed → re-tested).

| Component | Path | Evidence |
|---|---|---|
| Toolchain (no admin) | `tools/devenv.py`, `config/deps.*` | MSVC 14.51 + NuGet Windows SDK 10.0.28000 + venv CMake 4.5.1/Ninja 1.13.2; all deps hash + Authenticode + Defender verified |
| Toolchain integrity | `tools/security/toolchain_integrity.py` | found 1 corrupt installed MSVC header and bridged it with a verified project-local copy (overlay retired 2026-12-10, see open issues) |
| Core | `src/core` | JSON writer, thread-safe test framework (exit 77 = all cases skipped), QPC timer, logging |
| Runtime | `src/runtime` (7 test exes) | topology/CPU sets, CPUID host ISA, thread policy (CPU sets/QoS/MMCSS), lock-free job system, guest memory (placeholders, fixed views, code caves), CPU bench |
| GPU core | `src/gpu` (5 test exes) | D3D12 device (Agility 1.621 exe-local), full caps dump, UMA allocator + frame ring, build-time DXC shaders, PSO library cache, microbench; pixel-exact triangle test |
| GPU extensions | `src/gpu_ext` (5 test exes) | XeSS 3.0.2 SR/FG/XeLL probe, DirectStorage 1.4 (GDeflate + Zstd codec round trip), DXCore NPU, flip-model frame-pacing harness |
| Recompiler | `src/recompiler`, `vi_recomp.exe` (9 test exes + 7 CLI tests) | ELF64/PE32+ loaders (fuzzed), Zydis decoder, CFG + jump tables, AMD-only/hazard compat scanner, SSE4a EXTRQ/INSERTQ VEH emulation verified on this Intel CPU, x86-64→C++ lifter with differential tests (455 real ntdll functions lifted on 2026-12-09, 7 diff-tested with 0 mismatches; OS-build dependent — re-measured in wave 1: 266 of 2,430 export roots, identical between wave-0 and wave-1 builds) |
| Hardware probe | `tools/hw_probe` | `config/hardware_profile.json` → `docs/HARDWARE_PROFILE.md` |
| Ingestion and security tools | `tools/ingest_dump`, `tools/ingest_ref_docs`, `security/audit_repo.py` | pytest suite; provenance gate refuses confidential SDK docs |
| Reference library | `third_party/_quarantine` (24 repos), `docs/vendor` (4 PDFs) | audited: `security/DEPENDENCY_AUDIT.md` §4, `docs/KNOWLEDGE_INDEX.md` |

## Open issues and known limits

### Owner actions

1. **Quiet-machine campaign (OA-6)** — see "Deliberately left". It also closes the FMA anomaly
   below (campaign measurement M1).
2. **GTA V Enhanced rehearsal (OA-7)** — optional; owned, not installed. If it is run, Intel's fix
   for blurry Post FX Very High/Ultra in GTA V Enhanced needs driver 32.0.101.8974 or later; the
   installed driver is 32.0.101.8860 (research digest, GTA V topic).
3. **Toolchain precautions.** The cause of the corrupt MSVC header is unexplained: a Defender full
   scan and Windows Memory Diagnostic are still open. Visual Studio repair itself still fails on
   the test-tools package (installer `OverflowException`, `security/DEPENDENCY_AUDIT.md` §2).
4. **Before the repository goes public** — done on 2026-12-11: the checklist in
   `docs/SCOPE_AND_LEGAL.md` is closed (evidence log, "Public release").
5. Optional tools: PIX and PresentMon console (`winget install --id Microsoft.PIX -e`,
   `winget install --id Intel.PresentMon.Console -e`).

Resolved:

- **Corrupt MSVC header** — resolved 2026-12-10 by the owner: the header was replaced with the
  SHA-256-verified official copy; `toolchain_integrity.py` → 303 identical, 0 corrupt; the overlay
  is retired.
- **ETW capture privilege (OA-4)** — done 2026-12-10: the account is in *Performance Log Users*;
  live capture runs unelevated.
- **Graphics Tools (OA-5)** — done 2026-12-10: the D3D12 debug layer and GPU-based validation work;
  GPU tests fail on any validation error.
- **`isa_spec_manager` promotion** — done 2026-12-10 (the owner closed the repo in VS Code).

### Measurement questions left to the campaign

- **FMA anomaly:** single-thread AVX2 FMA measured 47 GFLOPS on a P-core vs 84 on an LP-E core — the
  P-core was likely clock-limited during the probe (memory load was 95 %); re-run `hw_probe` with
  apps closed (M1).
- Capture overhead and telemetry overhead are unmeasured (M2, M3); the null-workload noise floor is
  unmeasured (M4).
- Whether driver 32.0.101.8860 reports Intel XeSS-FG frame types in ETW is unverified (M5); until
  then frame-generation runs are tagged `fg_unverified`.
- Which energy source to report as "GPU W" (RAPL PP1 or IGCL) is undecided (M6).
- procctl: whether a child process inherits process-default CPU sets (one wave-1 observation says
  no, see the measured facts below) and whether they retarget running threads, Game Mode allocation
  for a foreground D3D12 app, and whether the power-mode *set* path needs elevation on build 26340
  (M7; the set path is opt-in, `VI_TEST_ALLOW_POWER_MODE=1`).
- Present modes of refrender windowed vs borderless and whether hardware independent flip is
  observed (M8); the first real refrender sweep with the smoothness objective (M10).

### Known limits — Track A

- **Capture edges:** a capture never reports a swap chain's first present or its last displayed
  present (metrics need the next one), and frame 0 is never captured, so `app_frame_id` windows need
  `--warmup >= 1`. A measured window must end before the application's last frames;
  `benchmark.window: trailing_frames` is correct only if the title keeps presenting after the
  benchmark.
- **XeLL:** libxell occasionally returns a report under the wrong frame id; refrender accepts only
  unique ids rising with time and counts conflicts. Not reproduced in 275 runs after the fix; the
  cause is unproven (untested idea: refrender's first frame id 0).
- **Statistical power:** with 6 paired blocks Holm across two or more candidates can never reach
  α = 0.05; use ≥ 7 blocks for 2–3 candidates and ≥ 8 for up to 6 (`report.json` has a `power`
  block).
- **Console signals:** only Ctrl+C is shielded from a directly launched title; Ctrl+Break or
  closing the console still reach it.
- **Telemetry:** no unelevated temperature source on this machine (IGCL reports 0 sensors), so
  throttling is inferred from proxies; the ControlLib Authenticode gate checks chain validity, not
  signer identity.
- **Capture session sweep:** only `vi_*.exe` and `test_capture_*.exe` count as live owners of a
  `VI-Capture-<pid>` session; a new in-process capture user must follow that naming or extend
  `vi::capture::is_capture_image_name`.
- **GTA V manifests:** `gtav_enhanced.json` has 3 PCGamingWiki-sourced knobs, unverified and
  read-only until learn mode confirms them; `gtav_legacy.json` has none.
- **Validation coverage:** `test_refrender_gbv` runs the debug layer and GPU-based validation on
  refrender's headless path only (both barrier models).
- **Unattended runs and the foreground gate:** a run whose window never takes the focus fails
  `vi_tune`'s foreground gate, so the campaign's own sweep (M10) needs its labelled re-analysis. A
  manifest flag such as `benchmark.requires_foreground: false` would fix this (not implemented).

### Known limits — Track B

- **`b2_backend`:** intra-wave ordering for global (UAV) memory is not handled (only LDS gets sync
  points), and inter-wave spin-waits without `s_barrier` end in a `StepLimit` fault. Step limits
  differ: the interpreter counts IR instructions (default 2^24), the GPU counts dispatcher cases
  (2^20).
- **Intel driver-compiler miscompile** (UMD 32.0.101.8860): worked around by salted loop-carried
  writes; not reduced to a minimal shader (candidate bug report to Intel). Re-test after every
  driver update (`RUNBOOK.md`).
- **NaN bits:** which NaN wins when several operands are NaN is B2's choice, not verified on RDNA2
  hardware.
- **`b2_ir`:** `S_BRANCH` has no semantics entry (the table covers corpus opcodes only); denorm modes
  0–2 are untested.
- **`b2_decoder`:** text formatting outside the corpus (DPP, MIMG, MUBUF/MTBUF, EXP, VINTRP, VOP3P
  modifiers, VOP3 op_sel, symbolic hwreg/sendmsg) is not checked against LLVM; stripped ET_DYN
  objects with only `.dynsym` kernel descriptors are rejected by design. The tinyxml2 8.0.0
  asserts (CVE-2024-50614/50615) are live only in Debug builds of the test-only oracle.
- **`b1_bridge`:** growable-function-table `RUNTIME_FUNCTION_INDIRECT` entries for depth-0
  trampolines are undocumented by Microsoft (verified empirically only); CLZERO and VEX
  `VRCP/VRSQRT` ymm trampolines are never unwound in a test; functions whose language handler is
  not `__C_specific_handler` (C++ EH, GS checks) get no trampolines.
- **RCP/RSQRT:** the IEEE-deterministic replacement is not bit-identical to AMD or Intel
  approximations.

### Known limits — process and tooling

- **Must-run gate:** a test executable whose cases partly pass and partly `VI_SKIP` exits 0, so
  partial skips are invisible to `check_must_run`.
- **Corpus regeneration** (`build_corpus.py --build`) needs WSL with clang-18 (no ld.lld-18, hence
  ET_REL objects); run `wsl --shutdown` before any benchmark. `--check` needs no WSL.
- **Hardware profile:** `hw_probe --only <section>` merges into the `--out` profile; regenerate
  `config/hardware_profile.json` and `docs/HARDWARE_PROFILE.md` together (a python test checks they
  match).
- **Live-ETW tests share the stand-in's image name.** `capture_oracle`, `capture_oracle_fg` and
  `tune_e2e_etw` from two build directories must not run at the same time: `vi_tune` finds the
  title by image name, sees the other renderer and refuses with exit 3 ("settings are locked"), as
  designed.
- **One-off failure, not reproduced:** `capture_oracle_fg` failed once during the cleanup (48
  duplicated app frame ids; passed on rerun and in two later full runs; the XeSS-FG frame-id path is
  a candidate cause). The earlier intermittent `test_tune_settings_txn` failure is explained and
  fixed (fix round: transient file holders and `atomic_write`).
- **Output that is not byte-reproducible:** `vi_recomp patch-plan` depends on the core class it
  runs on (the host CPUID snapshot differs between P and LP-E cores), and `vi_gpu_xlat --dxil`
  differs between runs (DXC runs with `-Zi -Qembed_debug`; cause not confirmed). The emitted HLSL
  is reproducible.

## Key measured facts

From `config/hardware_profile.json` (full table: `docs/HARDWARE_PROFILE.md`), generated 2026-12-09
on AC in the Best performance power mode with 95 % memory load — not a quiet machine:

- Arc 140V: FL 12_2, **SM 6.10 verified by execution** (Agility 1.621; the OS runtime alone reports
  6.8, a Phase 0 observation the profile does not record), UMA=1, **CacheCoherentUMA=0** →
  GPU-upload-heap zero-copy with write-combined CPU writes; WaveLaneCountMin/Max 16/32.
- GPU microbench: FP32 FMA **2.54 TFLOPS best** (theoretical ≈3.99); compute copy **47 GB/s**
  (94 GB/s read+write traffic vs 136.5 theoretical); copy engine 37 GB/s.
- XeSS-SR optimal inputs for 1920×1200: Ultra Perf 640×400 · Perf 835×522 · Balanced 960×600 (2.0×)
  · Quality 1130×706 · Ultra Quality 1280×800 · Ultra Quality Plus 1477×924.
- CPU: P-cores on logical processors 0–3 (12 MB L3), LP-E cores on 4–7 (4 MB L2, no L3).
  Core-to-core one-way: P↔P 118 ns, P↔E 190 ns, E↔E 50 ns. 8-thread read bandwidth 57 GB/s.
  Single-thread AVX2 FMA: 47 GFLOPS (P-core) vs 84 (LP-E), see the FMA anomaly above.
- The panel runs at 60 Hz, but DWM timing reports 100 Hz.

Measured during the waves (facts, not timings; details in the integration notes of
`docs/PHASE1_DESIGN.md`):

- **3 displays are attached** (60 Hz primary + two at 100 Hz, which explains the 100 Hz DWM timing);
  HAGS is enabled.
- IGCL (ControlLib 1.2.291.0) exposes 0 temperature sensors and 0 power domains; PDH "Processor
  Frequency" reads a constant 2200 MHz (use *Actual Frequency*).
- `[WaveSize(32)]` is accepted and honoured; `[GroupSharedLimit]` round-trips at 49,152 bytes and
  65,536 is rejected at PSO creation; `-denorm preserve` keeps all 7 f32 denormal cases and
  `-denorm ftz` flushes all 7.
- A grandchild process inherits only memory priority from its parent (not default CPU sets,
  priority class or QoS); Game Mode allocated no CPU sets.
- Before the end-of-trace fix, PresentData held 27 of 120 presents at stop (`test_capture_live`).
