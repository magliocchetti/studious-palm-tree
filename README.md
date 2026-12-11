# studious-palm-tree

studious-palm-tree finds the best game settings for one specific laptop by measuring instead of
guessing. You name a game and the settings to compare; it runs the game's benchmark again and
again, records the frames the game presents and the power the chip draws, all from outside the
game, and reports which settings really make the game smoother and which differences are only
noise. Beside that tool sits a compact, heavily tested study of how console code can be translated
to run on a PC. Everything is built for and measured on one thin-and-light machine: a Lenovo Yoga
Slim 7 14ILL10 with an Intel Core Ultra 7 258V (4 performance cores + 4 low-power efficiency
cores), Intel Arc 140V integrated graphics, 32 GB of LPDDR5X-8533 memory shared by CPU and GPU, a
1920×1200 60 Hz panel and Windows 11 (`config/hardware_profile.json`, rendered as
`docs/HARDWARE_PROFILE.md`).

> **Status: parked until the official PC release of GTA VI.** Both tracks are built and tested on
> the target laptop. No quiet-machine measurement results are published yet, GTA VI has no PC
> version yet, and nothing has been tried on other hardware. Release-day steps are in
> [`docs/GTA6_PC_RELEASE_PLAYBOOK.md`](docs/GTA6_PC_RELEASE_PLAYBOOK.md); the evidence log is
> [`STATE.md`](STATE.md).

## An example

Suppose the question is: *on this laptop, does Intel XeSS upscaling give smoother frames than
rendering natively at a lower resolution, or is the difference noise?* `vi_tune` answers it like
this:

1. It reads the game's manifest (`config/games/<id>.json`): where the settings file lives, which
   settings it may change, how to launch the game, and the anti-cheat limits.
2. It plans a sweep: the current settings (the baseline) and every candidate, repeated in
   randomized paired blocks. The default number of blocks is the smallest that lets the corrected
   test reach significance: 6 for one candidate, 7 for two or three, 8 for four to six.
3. For each run it records the settings file in an undo journal, writes the new values, launches
   the game, captures the presented frames through Windows event tracing (ETW), samples power and
   clocks, measures a fixed window, and restores everything.
4. It excludes from the statistics every run that fails a validity gate (events lost, focus lost,
   power source changed, settings rewritten by the game, too few frames for a 1 % low, ...) and
   records why.
5. For each candidate it reports the shift of the chosen objective (by default the 1 % low frame
   rate) with an exact confidence interval and a corrected p-value, or "indistinguishable".

The result is `report.md`, `report.json` and `results.csv` in
`%LOCALAPPDATA%\studious-palm-tree\tune\runs\<game>-<time>\`. `vi_tune` changes settings only for
the duration of each run; there is no command that applies the winner permanently, so you set it in
the game yourself.

## Who it is for

- **Players** on this laptop: one command per question instead of hand-tuning by feel, with an
  honest "no measurable difference" when that is the answer. Supporting a new game needs a manifest,
  not new code; `vi_tune learn` watches you launch the game and change one setting at a time, then
  proposes a local overlay with the process and settings it observed (game files are only read).
- **Researchers**: a measurement method that can be checked. Runs are the statistical unit,
  candidates are paired by randomized block, the statistics are exact and nonparametric
  (Hodges–Lehmann shift, sign-flip test, Holm correction; sources cited in
  `src/tune/include/vi/tune/stats.h`), every run passes or fails named validity gates, and every
  report carries a reproducibility block (git commit, PresentMon commit, driver, OS build, seed).
  Integration tests check the ETW frame capture against the renderer's own frame log.
- **Studio developers**: what an outside tool can see and change without injecting code into the
  game (PresentMon ETW events and frame-type markers, settings files, launch options, process
  knobs within anti-cheat limits), plus a compact reference for translating AMD RDNA2 shader code
  to DirectX 12 with bit-exact tests, and a reproducer for an Intel driver shader-compiler
  miscompile (wave-3/4 notes in `docs/PHASE1_DESIGN.md`).

## The two tracks

**Track A — `vi_tune`**, measured settings tuning from outside the game:

- frame times through ETW, analysed by a hash-locked subset of Intel's MIT-licensed PresentMon
  v2.6.1 (`src/capture`);
- package power and energy, the CPU-core and GPU energy counters, clocks, GPU engine load,
  battery and power mode, all without admin rights (`src/telemetry`);
- limited-rights process control: CPU sets, priority, power throttling, timer resolution, memory
  priority, and (only when opted in after a dry run) power mode and background shaping; every
  change is journaled before it is applied and can be undone after a crash with `vi_tune recover`
  (`src/procctl`);
- the tuning engine and CLI: manifests, journaled settings transactions, sweep planner, validity
  gates, scoring, statistics, reports (`src/tune`, `tools/vi_tune`).

It never injects code or reads or writes a game's memory, and caps its access to anti-cheat titles
at the limited rights that Microsoft's documentation does not list as strippable by an anti-cheat
handle filter. It is validated on an in-tree D3D12 stand-in renderer (`src/refrender`), which also
exercises XeSS upscaling, XeSS frame generation, XeLL and DirectStorage.

**Track B — console-translation study**, tested on inputs created in this repository plus this
machine's own `kernel32.dll` and `ntdll.dll` (read from disk, never modified). The PS5's CPU is an
x86-64 AMD Zen 2 (`docs/KNOWLEDGE_INDEX.md`), so most guest machine code can run natively here;
AMD-only instructions, CPUID, timers and system calls still need patching or reimplementing, and the
GPU side is the hard part.

- **B1, x86-64:** loaders, decoder, control-flow recovery, a C++ lifter, a patcher that replaces
  AMD-only and hazardous instructions (exactly for SSE4a EXTRQ/INSERTQ; deterministic IEEE results
  for RCP/RSQRT, deliberately not bit-identical to either vendor; CPUID from a table; rebased
  RDTSC), and an ISA bridge that loads a PE32+ guest and runs it natively with patches, import
  stubs, unwind data and SEH (`src/recompiler`, `src/isa_bridge`).
- **B2, RDNA2 shaders:** a decoder generated from AMD's machine-readable ISA specification, an SSA
  IR, a CPU interpreter and an HLSL/DXIL backend; all 15 original corpus kernels run on the Arc
  140V and match the interpreter and C++ references bit for bit (`src/gpu_xlat`,
  `tests/gpu_corpus`).
- **B3:** the stand-in renderer above, shared with Track A.

Established projects (shadPS4, RPCS3, Xenia, XenonRecomp, N64Recomp, ...) solve these problems at
full scale; this is a small study of the same ideas. GPL projects were read for ideas only; no
copyleft code is used.

## Status

| Area | Built and tested |
|---|---|
| Track A | ETW capture (replaying PresentMon's 6 gold ETL traces reproduces its console CSVs), telemetry, process control, tuning engine and `vi_tune` CLI, stand-in renderer with XeSS-SR, XeSS-FG, XeLL and DirectStorage; four live integration tests (capture vs the renderer's own frame log, with and without frame generation; process control applied by the renderer vs from outside; a full `vi_tune` sweep over live ETW) |
| Track B | B1 patcher and ISA bridge (the patched guest matches the reference models over 1000 seeded inputs per export); B2 decoder (all 1,453 corpus instructions decode as llvm-objdump-18 prints them), IR, interpreter and DXIL backend |
| Gates | At the last full integration (2026-12-11, recorded in `STATE.md`): clean build with 0 compiler/linker warnings, 139 CTest tests with 0 failed and 0 skipped, must-run gate 137 of 137, pytest 541 passed and 1 skipped |

Not done yet:

- **No published measurements.** The campaign script (`tools/campaign/run_campaign.py`) needs a
  quiet machine for about an hour; a run taken with other apps open is labelled *not quiet* and is
  never published as a result. Output format: `docs/measurements/README.md`.
- **No real game tuned yet.** The GTA V manifests ship read-only (every knob is marked unverified
  until learn mode confirms it on an installed copy), and the optional GTA V Enhanced rehearsal has
  not been run. GTA VI has no PC release and therefore no manifest.
- **One machine only, no CI.** Everything was built and tested on the target laptop; nothing has
  been tried on other hardware.

## What it is not

- **Not a way to play console games on PC.** No leaked or pirated builds, no NDA SDK material, no
  code derived from them, no decryption or DRM circumvention, ever (`docs/SCOPE_AND_LEGAL.md`).
- **Not a performance miracle.** It finds the best this hardware can do; it cannot add GPU power.
  The Arc 140V has about 2.6× less peak FP32 throughput and 3.3× less memory bandwidth than a PS5
  (`docs/ARCHITECTURE.md` §2).
- **Not an emulator.** Track B is a study on in-tree inputs; it runs no console software.

## Quick start

Requirements: Windows 11 x64, Visual Studio 2026 with the MSVC x64 tools (found through
`vswhere`; tested with MSVC 14.51), Git, and Python 3 (tested with 3.14.3). No admin rights are
needed to build. Run everything from a normal, non-elevated terminal at the interactive desktop:
some tests open windows, and `vi_tune` refuses to launch programs while elevated.

```bash
python -m venv .venv
.venv/Scripts/python.exe -I -m pip install cmake==4.5.1 ninja==1.13.2 pytest==9.2.0
.venv/Scripts/python.exe -I tools/fetch_deps.py               # pinned SDKs and libraries, hash-checked
.venv/Scripts/python.exe -I tools/devenv.py build release     # configure + build + ctest
.venv/Scripts/python.exe -I -m pytest tests/python -q
```

`tools/devenv.py` composes MSVC, the Windows SDK (an installed kit, else the NuGet packages
fetched above) and the venv's CMake and Ninja. PresentMon v2.6.1 (needed for ETW capture) and AMD's
`isa_spec_manager` (a test-only oracle) are third-party source trees: they enter through the
quarantine → audit → promote procedure in `security/README.md`, not through `fetch_deps.py`.
Without PresentMon, `vi_capture` is built without ETW support.

The full milestone gate (a clean rebuild with 0 warnings, CTest with a JUnit report, the must-run
check, pytest, the corpus and PresentMon-subset hash checks) and the owner actions some tests need
(*Performance Log Users* membership for live ETW, the Windows *Graphics Tools* feature for the
D3D12 debug layer) are in [`RUNBOOK.md`](RUNBOOK.md). The must-run check fails a milestone if any
required test is missing, skipped, not run or failed, so a test can never pass by skipping. Each
`--gate` names an owner action that has been done (the list is in `RUNBOOK.md`); leave out the ones
you have not done, for example `OA-4` without *Performance Log Users*:

```bash
.venv/Scripts/python.exe -I tools/devenv.py -- ctest --test-dir build/release --output-junit junit.xml
.venv/Scripts/python.exe -I tools/ci/check_must_run.py --junit build/release/junit.xml --wave W4 --cumulative \
  --gate OA-1 --gate OA-3 --gate OA-4 --gate OA-5
```

Then ask `vi_tune` whether the machine is ready, and try it on the stand-in renderer:

```bash
build/release/bin/vi_tune.exe doctor                     # read-only readiness report with fix-it text
build/release/bin/vi_tune.exe games list                 # known games; `games show <id>` lists each knob's provenance
build/release/bin/vi_tune.exe plan refrender --plan ofat --knob render_scale=0.5,1.0   # applies nothing
build/release/bin/vi_tune.exe sweep refrender --plan ofat --knob render_scale=0.5,1.0 --capture inproc
```

`plan` changes nothing; it prints the exact settings diff, the run count and an estimated duration.
For this example it plans 13 runs (one null-workload run, then 2 configurations × 6 blocks) and
estimates about 40 minutes. The sweep opens a borderless, monitor-sized window for every run and
waits between runs until package power is back near idle (at most 120 s by default), so leave the
laptop alone while it runs. `--capture inproc` reads the renderer's own frame log and needs no
privilege; `--capture etw` needs *Performance Log Users*. Ctrl+C finishes the current run, restores
every change and leaves the sweep resumable with `--resume <dir>`.

## Documentation map

| Document | What it is for |
|---|---|
| [`STATE.md`](STATE.md) | status and evidence log: test counts, review findings, measured facts (frozen while parked) |
| [`RUNBOOK.md`](RUNBOOK.md) | build and test gates, maintenance, dependency and PresentMon bumps, driver re-tests, running the measurement campaign |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | components, build targets and data flow of both tracks, design decisions, future work |
| [`docs/GTA6_PC_RELEASE_PLAYBOOK.md`](docs/GTA6_PC_RELEASE_PLAYBOOK.md) | what to do on the day GTA VI's PC version comes out |
| [`docs/OPTIMIZATION_PLAYBOOK_258V.md`](docs/OPTIMIZATION_PLAYBOOK_258V.md) | hardware tactics for this machine, each tied to a measured or cited fact |
| [`docs/HARDWARE_PROFILE.md`](docs/HARDWARE_PROFILE.md) | the measured hardware profile, generated from `config/hardware_profile.json` (never hand-edited) |
| [`docs/KNOWLEDGE_INDEX.md`](docs/KNOWLEDGE_INDEX.md) | sources, fact checks and the audited reference repositories |
| [`docs/SCOPE_AND_LEGAL.md`](docs/SCOPE_AND_LEGAL.md) | legal scope, hard lines, public-release checklist |
| [`docs/measurements/README.md`](docs/measurements/README.md) | output format of the measurement campaign |
| [`docs/PHASE1_DESIGN.md`](docs/PHASE1_DESIGN.md) | historical design record; its integration notes hold root causes and known limits |
| [`docs/research/PHASE1_RESEARCH_DIGEST.md`](docs/research/PHASE1_RESEARCH_DIGEST.md) | historical research record behind the design |
| [`docs/vendor/README.md`](docs/vendor/README.md) | vendor PDFs used as references (not committed; URLs and hashes) |
| [`security/README.md`](security/README.md) | quarantine → audit → promote, and the offline data-intake tools |
| [`security/DEPENDENCY_AUDIT.md`](security/DEPENDENCY_AUDIT.md) | how every dependency was obtained and audited |
| [`tests/gpu_corpus/README.md`](tests/gpu_corpus/README.md) | the hash-locked gfx1030 kernel corpus |
| [`CLAUDE.md`](CLAUDE.md) | engineering rules for coding agents working in this repository |
| [`LICENSE`](LICENSE), [`NOTICE`](NOTICE), [`CITATION.cff`](CITATION.cff), [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) | licences, attribution, how to cite |

## Repository layout

| Path | Contents |
|---|---|
| `src/core`, `src/runtime` | shared foundation: JSON, CSV, SHA-256, file system and undo journal, test framework; CPU topology, thread and process policy, job system, guest memory |
| `src/gpu`, `src/gpu_ext` | D3D12 device and capabilities, UMA allocator, build-time shaders, PSO cache; XeSS, DirectStorage, NPU and frame-pacing probes |
| `src/capture`, `src/telemetry`, `src/procctl`, `src/tune` | Track A: ETW frame capture, telemetry sampler, process control, tuning engine |
| `src/refrender` | the D3D12 stand-in renderer (Track B3, Track A's validation target) |
| `src/recompiler`, `src/isa_bridge` | Track B1: x86-64 loaders, decoder, CFG, lifter, patcher; the ISA bridge |
| `src/gpu_xlat` | Track B2: RDNA2 code-object reader, decoder, IR, interpreter, HLSL/DXIL backend |
| `tools/vi_tune` | the `vi_tune` command-line tool |
| `tools/campaign` | the one-command measurement campaign (`run_campaign.py`) |
| `tools/hw_probe` | hardware probe and the profile renderer |
| `tools/` (other) | `tools/devenv.py` (build environment), `tools/fetch_deps.py`, `tools/ci/check_must_run.py`, `tools/gpu_corpus/build_corpus.py`, `tools/gen_rdna2_tables.py`, `tools/ingest_dump/` and `tools/ingest_ref_docs/` (offline data intake), `tools/security/toolchain_integrity.py` |
| `config/` | game manifests (`games/`), hardware profile, dependency manifest and lock, PresentMon subset lock, must-run lists |
| `tests/` | C++ unit tests per component, live integration tests, Python tests, the gfx1030 kernel corpus |
| `security/` | quarantine audit tool, audit reports and log, dependency audit, toolchain integrity record |
| `docs/` | the documents in the map above; `docs/measurements/` receives published campaign results |
| `cmake/` | dependency targets and the build-time shader compiler |

Each component builds on its own through a `VI_BUILD_<X>` CMake option (`src/core` is always
built). The command-line tools (`vi_capture`, `vi_telemetry_probe`, `vi_runtime_probe`, `vi_recomp`,
`vi_isa_bridge`, `vi_gpu_xlat`) live next to their components; all executables land in
`build/release/bin/`.

## Engineering practices

- Every component was implemented, then reviewed independently and adversarially, then integrated
  with a clean rebuild (0 compiler warnings at `/W4`) and the full test suite.
- Tests assert correctness, never timing. A milestone fails if a required test is skipped.
- No hardware number without a measurement (`config/hardware_profile.json`) or a citation
  (`docs/KNOWLEDGE_INDEX.md`); no API, structure or constant used without checking the real header
  or a primary specification.
- Third-party source goes through quarantine → static audit → Defender scan → promotion; binaries
  come only from official vendor channels with pinned hashes and verified signatures.
- Anything that changes the machine (settings files, process knobs, power mode) is journaled before
  the change and restored afterwards.

The `vi_` prefix in code and tool names (as in `vi_tune`) comes from the project's working title,
VI-NATIVE.

## Licence

- **Code:** Apache License 2.0 ([`LICENSE`](LICENSE)). Redistributions must keep the attribution in
  [`NOTICE`](NOTICE).
- **Documentation and measurement data** (`docs/`, `README.md` and the other Markdown files):
  Creative Commons Attribution 4.0 International (CC BY 4.0), except where noted; reuse with
  credit.
- **Citing:** [`CITATION.cff`](CITATION.cff) (GitHub shows it as "Cite this repository").
- **Third-party components:** [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

Copyright 2026 Giovanni Magliocchetti
([github.com/magliocchetti](https://github.com/magliocchetti)).
GTA, Grand Theft Auto and Rockstar Games are trademarks of their respective owners; this project is
not affiliated with or endorsed by them and contains no game assets or data.
