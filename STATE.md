# STATE — read this first

_Last updated: 2026-12-09 (Phase 0 complete; Phase 1 design complete, implementation not started). Owner direction: **Option 3 — both tracks**; public
portfolio release when complete (see `docs/SCOPE_AND_LEGAL.md` → "Before the repository goes public")._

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

## Phase 1 design — COMPLETE ✅ (not implemented)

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

Owner decisions the plan needs (details in the design, §4): **OA-1** approve deleting the 2 vendored
tool `.exe` files from the quarantined PresentMon (or `promote --force` with justification) ·
**OA-2** pin PresentMon HEAD `02aa0982` (2.7.0-dev) or re-clone tag v2.6.1 · **OA-3** approve the
trust-on-first-use fetch of AMD's ISA XML zip (AMD publishes no hash) · **OA-4** Performance Log
Users membership · **OA-11** power-mode changes and background shaping stay OFF unless opted in per
sweep after a dry-run diff.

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
  then `llvm-objdump-18 -d --mcpu=gfx1030`. AMD ISA XML license is unstated on GPUOpen.
- GTA V rehearsal (28 findings): one generic, data-driven game adapter (`config/games/<id>.json`
  manifests) so GTA VI needs a new manifest, not new code. Settings live in
  `Documents\Rockstar Games\<folder>\settings.xml` (resolve Documents via `SHGetKnownFolderPath`
  — OneDrive redirection); `pc_settings.bin`/`cfg.dat` are backup-only. Launch only through the
  platform launcher, never with process handles on the game; Story Mode may use `-nobattleye`.
  No unsourced constants are shipped — learn mode fills the rest once the game is installed.

## Next — what `CONTINUE` does

**Nothing is running and no implementation has started** (owner's instruction, 2026-12-09).
`CONTINUE` = start **Phase 1 implementation, wave 0** of `docs/PHASE1_DESIGN.md`, after answering
the wave-0 gates (OA-0 is the CONTINUE itself; OA-2 PresentMon pin; OA-8 keep WSL clang-18).
Each wave follows design rule R8: implement (parallel, disjoint owned paths) → independent
adversarial review → integrate (`devenv.py build release`, 0 warnings, full ctest + JUnit,
`check_must_run`, pytest) → update STATE.md → commit + push → report → **STOP** until the next
`CONTINUE`. Track A = `vi_tune` (capture, telemetry, process policy, sweeps, optimizer, reports;
validated on the in-tree reference renderer, then GTA V Enhanced if owned, then GTA VI's official PC
release). Track B = ISA bridge end-to-end, RDNA2→DXIL shader translator, native reference renderer.
