# STATE — read this first

_Last updated: 2026-12-09 (end of Phase 0). Owner direction: **Option 3 — both tracks**; public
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
4. **ETW capture privilege** for Track A: add the user to *Performance Log Users*
   (`net localgroup "Performance Log Users" %USERNAME% /add`, admin, then sign out/in) — exact
   requirement to be confirmed by the Phase 1 research.
5. **Investigate:** single-thread AVX2 FMA measured 47 GFLOPS on a P-core vs 84 on an LP-E core —
   P-core likely clock-limited during the probe (memory load was 95%); re-run `hw_probe` with apps closed.
6. Before public release: license, neutral rename, history sweep, CI (checklist in `docs/SCOPE_AND_LEGAL.md`).

## Next — what `CONTINUE` does

Phase 1 implementation, following `docs/PHASE1_DESIGN.md` (research-grounded, adversarially
critiqued design) wave by wave: **Track A** = `vi_tune` (external frame-time capture, telemetry,
anti-cheat-safe process policies, settings sweeps, optimizer, reports; validated first on the in-tree
reference renderer, then GTA V Enhanced if owned, then GTA VI's official PC release) and **Track B** =
ISA bridge end-to-end, RDNA2→DXIL shader translator, native reference renderer for the 258V.
Each wave: implement (parallel, disjoint paths) → independent adversarial review → integrate → full
build + tests → commit + push. Stop and report after each wave.
