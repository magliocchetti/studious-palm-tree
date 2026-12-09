# STATE — read this first

_Last updated: 2026-12-09 (Phase 0 complete; Phase 1 design complete; **Phase 1 wave 0 complete**,
waves 1–5 not started). Owner direction: **Option 3 — both tracks**; public portfolio release when
complete (see `docs/SCOPE_AND_LEGAL.md` → "Before the repository goes public")._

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
| Recompiler | `src/recompiler`, `vi_recomp.exe` | ✅ 9 test exes + 7 CLI tests | ELF64/PE32+ loaders (fuzzed), Zydis decoder, CFG + jump tables, AMD-only/hazard compat scanner, SSE4a EXTRQ/INSERTQ VEH emulation verified on this Intel CPU, x86-64→C++ lifter with differential tests (455 real ntdll functions lifted, 7 diff-tested with 0 mismatches) |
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

1. **Visual Studio repair** (admin) — then `toolchain_integrity.py` → 0 corrupt → delete `build/toolchain_overlay/`.
2. **Graphics Tools** optional feature (admin) — D3D12 debug layer/GBV currently unavailable
   (`DXGI_ERROR_SDK_COMPONENT_MISSING`); GPU tests' "0 validation errors" checks are vacuous until then.
3. **PIX + PresentMon** (`winget install --id Microsoft.PIX -e`, `--id Intel.PresentMon.Console -e`).
4. **ETW capture privilege** for Track A (verified by Phase 1 research — Microsoft docs + PresentMon
   code): PresentData uses an ordinary real-time ETW session, so *Performance Log Users* membership
   suffices (no full admin): `net localgroup "Performance Log Users" %USERNAME% /add` (one-time,
   admin), then sign out/in.
5. **Investigate:** single-thread AVX2 FMA measured 47 GFLOPS on a P-core vs 84 on an LP-E core —
   P-core likely clock-limited during the probe (memory load was 95%); re-run `hw_probe` with apps closed.
6. Before public release: license, neutral rename, history sweep, CI (checklist in `docs/SCOPE_AND_LEGAL.md`).
7. **Promote `isa_spec_manager` before wave 2** (no need to close VS Code): VS Code's Git integration
   watches `third_party/_quarantine/GPUOpen-Tools__isa_spec_manager/.git`, so Windows refuses the
   atomic rename (verified; the refusal rolled back cleanly). In VS Code's Source Control view,
   right-click that repository → *Close Repository*, then run
   `.venv/Scripts/python.exe -I security/audit_repo.py promote GPUOpen-Tools__isa_spec_manager`.
   Optional: stop VS Code scanning `third_party/` for nested repos (project-local, git-ignored
   `.vscode/settings.json`) — only with the owner's OK.

## Phase 1 design — COMPLETE ✅ (wave 0 implemented; waves 1–5 pending)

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

Owner decisions (details in the design, §4): OA-0/1/2/3 **answered** (see wave 0 above). Still open:
**OA-4** Performance Log Users membership (gates wave 4 + live capture) · **OA-5** Graphics Tools
(recommended before wave 2 sign-off) · **OA-6** quiet-machine protocol (wave 5) · **OA-7** GTA V
Enhanced owned/installed (optional rehearsal) · **OA-11** power-mode changes and background shaping
stay OFF unless opted in per sweep after a dry-run diff.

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

**Nothing is running.** Wave 0 is committed and pushed. **Wave 1 was started and then stopped by
the owner mid-implementation (2026-12-09, machine overloaded)**: the partial, unbuilt-as-a-whole,
unreviewed work of all four components is preserved on branch **`wip/phase1-wave1`** (commit
`c192000`, pushed); `main` is unchanged at wave 0. To resume: `git checkout wip/phase1-wave1` (or
merge it into a fresh work branch), then re-run wave 1's implement → review → integrate loop on top
of the partial files (implementers must first read what is already there). Consider running the four
components two at a time to keep the laptop responsive (each builds the whole tree).
`CONTINUE` = **Phase 1 wave 1** of `docs/PHASE1_DESIGN.md`: `capture` (vendored PresentData +
metrics from the promoted PresentMon v2.6.1 — mind the v2.6.1 API notes), `telemetry` (IGCL, PDH,
EMI, battery — all unelevated), `procctl` (limited-rights process knobs, statically forbidden
dangerous access rights), `b1_patcher` (owns `src/recompiler/**`; retires `mini_json`). Entry gate
OA-1 is satisfied. Wave-1 gate: `check_must_run --wave W1 --cumulative`.
Each wave follows design rule R8: implement (parallel, disjoint owned paths) → independent
adversarial review → integrate (`devenv.py build release`, 0 warnings, full ctest + JUnit,
`check_must_run`, pytest) → update STATE.md → commit + push → report → **STOP** until the next
`CONTINUE`. Track A = `vi_tune` (capture, telemetry, process policy, sweeps, optimizer, reports;
validated on the in-tree reference renderer, then GTA V Enhanced if owned, then GTA VI's official PC
release). Track B = ISA bridge end-to-end, RDNA2→DXIL shader translator, native reference renderer.
