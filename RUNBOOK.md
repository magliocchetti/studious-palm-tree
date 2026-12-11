# RUNBOOK

How to build, test, run and maintain studious-palm-tree on its target machine (Core Ultra 7 258V,
Arc 140V, Windows 11). Every command runs from the repository root in Git Bash. What the project is:
`README.md`; current status and test evidence: `STATE.md`; component design: `docs/ARCHITECTURE.md`.

## 1. Prerequisites

Building and testing need **no administrator rights**. Installed once on the machine:

| Need | Used here | Notes |
|---|---|---|
| Windows 11 x64 | Insider build 26340 | the GPU, capture and telemetry tests are written for this laptop |
| Visual Studio 2026 (18) with the MSVC x64 tools | Community, MSVC 14.51.36231 | `tools/devenv.py` finds it with `vswhere` (component `Microsoft.VisualStudio.Component.VC.Tools.x86.x64`) |
| Git for Windows | Git Bash | every command below uses Bash syntax |
| Python 3.14 and a project venv in `.venv` | Python 3.14.3; cmake 4.5.1, ninja 1.13.2, pytest 9.2.0 | always run it isolated: `.venv/Scripts/python.exe -I` |
| WSL Ubuntu with clang-18 / llvm-18 | only to **regenerate** the gfx1030 corpus | `build_corpus.py --check` needs no WSL |

No Windows SDK install is needed: `tools/fetch_deps.py` fetches Microsoft's NuGet SDK packages and
`devenv.py` uses them when `vcvars64.bat` finds no installed kit. The original commands that
installed cmake, ninja and pytest into `.venv` were not recorded; the versions above are what
`.venv/Scripts/python.exe -I -m pip list` reports. To recreate the venv:

```bash
python -m venv .venv                       # a Python 3.14 interpreter
.venv/Scripts/python.exe -I -m pip install cmake==4.5.1 ninja==1.13.2 pytest==9.2.0
```

### 1.1 Third-party inputs on a fresh clone

`third_party/` is git-ignored, so a fresh clone has none of it. Two intake paths fill it:

```bash
# vendor packages, Zydis and the AMD ISA XML: digest-, Authenticode- and Defender-checked,
# recorded in config/deps.lock.json
.venv/Scripts/python.exe -I tools/fetch_deps.py
```

PresentMon v2.6.1 and AMD's isa_spec_manager are source trees and go through quarantine, audit and
promotion (`security/README.md`). PresentMon (the procedure of `security/DEPENDENCY_AUDIT.md` §5.1):

```bash
GIT_LFS_SKIP_SMUDGE=1 GIT_TERMINAL_PROMPT=0 git -c core.hooksPath=NUL -c submodule.recurse=false \
  clone --depth 1 --no-recurse-submodules --branch v2.6.1 \
  https://github.com/GameTechDev/PresentMon.git third_party/_quarantine/GameTechDev__PresentMon
rm third_party/_quarantine/GameTechDev__PresentMon/Tools/PresentBench.exe \
   third_party/_quarantine/GameTechDev__PresentMon/Tools/awk.exe   # unused prebuilt binaries (OA-1)
.venv/Scripts/python.exe -I security/audit_repo.py audit GameTechDev__PresentMon --defender
.venv/Scripts/python.exe -I security/audit_repo.py promote GameTechDev__PresentMon
```

isa_spec_manager was audited and promoted at commit `720736542c7177de7e7970dec53d6a4a72cfef52`. A
`--depth 1` clone holds only the newest commit, so fetch the pinned one explicitly before auditing:

```bash
q=third_party/_quarantine/GPUOpen-Tools__isa_spec_manager
GIT_LFS_SKIP_SMUDGE=1 GIT_TERMINAL_PROMPT=0 git -c core.hooksPath=NUL -c submodule.recurse=false \
  clone --depth 1 --no-recurse-submodules https://github.com/GPUOpen-Tools/isa_spec_manager.git "$q"
git -C "$q" -c core.hooksPath=NUL fetch --depth 1 origin 720736542c7177de7e7970dec53d6a4a72cfef52
git -C "$q" -c core.hooksPath=NUL -c submodule.recurse=false checkout --detach FETCH_HEAD
.venv/Scripts/python.exe -I security/audit_repo.py audit GPUOpen-Tools__isa_spec_manager --defender
.venv/Scripts/python.exe -I security/audit_repo.py promote GPUOpen-Tools__isa_spec_manager
```

Both sequences repeat the 2026-12-09/10 intake, but neither has been re-run on a fresh clone
*(unverified)*. Auditing rewrites `security/audit_reports/<name>.json` and appends to
`security/DEPENDENCY_AUDIT_LOG.jsonl`, both committed: commit those changes only if you mean to
replace the recorded audit.

Without PresentMon, `vi_capture` builds only its privilege probe and a CLI stub; without the AMD
ISA XML, the RDNA2 decoder has no tables. The tests that need them then skip, and the must-run gate
(§2) fails on those skips by design. The AMD archive is pinned trust-on-first-use: if AMD has
replaced the file behind its "latest" URL, `fetch_deps.py` fails closed (see §5.3).

### 1.2 Owner one-time actions (both done on this machine)

| Gate | What it unlocks | How (needs an administrator once) | Status |
|---|---|---|---|
| OA-4 | live ETW frame-time capture without elevation; `test_capture_live` and the four wave-4 integration tests | in an elevated Command Prompt run the command below, then sign out and back in. Microsoft warns that this group can read sensitive trace data | done 2026-12-10; `vi_capture --privilege` reports `"level": "perf_log_users"` (checked 2026-12-11) |
| OA-5 | D3D12 debug layer and GPU-based validation; `test_refrender_gbv` | Settings > System > Optional features > Add an optional feature > *Graphics Tools*, or the PowerShell command below ([Microsoft Learn](https://learn.microsoft.com/windows/ai/directml/dml-debug-layer)) | done 2026-12-10; `test_refrender_gbv` passed in the waves 3–4 must-run gate |

```bat
net localgroup "Performance Log Users" %USERNAME% /add
```

```powershell
Add-WindowsCapability -Online -Name "Tools.Graphics.DirectX~~~~0.0.1.0"
```

Run builds, tests and `vi_tune` **unelevated**: `procctl` child-spawning cases skip when elevated,
and `vi_tune` allows only manual game launches from an elevated token (exit 7 otherwise).

## 2. Build and test gates

Quick path (configure, build and run ctest with the `release` presets):

```bash
.venv/Scripts/python.exe -I tools/devenv.py --print           # resolved MSVC + Windows SDK, as JSON
.venv/Scripts/python.exe -I tools/devenv.py build release
```

The full gate used to close every Phase 1 wave. All of it must pass:

```bash
# 1. configure, rebuild from clean; count compiler/linker warnings in the log (must be 0)
.venv/Scripts/python.exe -I tools/devenv.py -- cmake --preset release
.venv/Scripts/python.exe -I tools/devenv.py -- cmake --build build/release --clean-first \
  > build/build_release.log 2>&1; echo "build exit $?"
grep -cE "warning (C|LNK)[0-9]+" build/build_release.log

# 2. every ctest target with a JUnit report (a relative path lands in build/release/)
.venv/Scripts/python.exe -I tools/devenv.py -- ctest --test-dir build/release --output-junit junit_final.xml

# 3. must-run gate: every wave's list, with every owner gate granted on this machine
.venv/Scripts/python.exe -I tools/ci/check_must_run.py --junit build/release/junit_final.xml \
  --wave W4 --cumulative --gate OA-1 --gate OA-3 --gate OA-4 --gate OA-5

# 4. Python tools (ctest also runs them as `python_tools`)
.venv/Scripts/python.exe -I -m pytest tests/python -q

# 5. hash locks: gfx1030 corpus and the staged PresentMon subset
.venv/Scripts/python.exe -I tools/gpu_corpus/build_corpus.py --check
.venv/Scripts/python.exe -I src/capture/tools/pm_subset_lock.py --check
```

`check_must_run.py` compares the JUnit report with `config/must_run.json`: a listed test that is
missing, skipped (exit 77), not run, disabled or failed fails the gate, so a milestone cannot pass on
a skipped test. It cannot see single cases skipped inside a test executable that still exits 0
(`STATE.md`, known limits). `--cumulative` also checks every earlier wave; W5 (the campaign) has no
tests of its own. Tests tied to an owner gate are checked only when that gate is passed with
`--gate`:

| `--gate` | Tests it adds |
|---|---|
| OA-1 (PresentMon promoted) | `test_telemetry_igcl_live` |
| OA-3 (AMD ISA XML) | `test_decoder_corpus`, `test_decoder_oracle`, `test_decoder_fuzz`, `test_code_object_corpus`, `test_code_object_malformed`, `python_tools` |
| OA-4 (Performance Log Users) | `test_capture_live`, `capture_oracle`, `capture_oracle_fg`, `procctl_self_vs_external`, `tune_e2e_etw` |
| OA-5 (Graphics Tools) | `test_refrender_gbv` |

Every recorded run of this gate is in the `STATE.md` evidence log. The waves 3–4 integration
(2026-12-11) ran 139 ctest targets with 0 failed and 0 skipped, and must-run passed 137 of 137.
Step 3 on that report (`build/release/junit_w4.xml`, 139 test cases, all run) prints:

```text
MUST-RUN W4 (cumulative): 137 required, 137 passed, 0 offender(s)
```

Notes:

- Several GPU and capture tests open windows on the desktop and run serially; `tune_e2e_etw` alone
  took 640 s in the waves 3–4 gate (`build/release/junit_w4.xml`). Run the suite from an unlocked,
  interactive session.
- On a busy laptop, limit build parallelism, still through the wrapper (it supplies the MSVC and
  Windows SDK environment):
  `.venv/Scripts/python.exe -I tools/devenv.py -- cmake --build build/release --parallel 4`.
- Regenerating the corpus (`build_corpus.py --build`) needs WSL with clang-18; run `wsl --shutdown`
  afterwards, before any measurement.
- Golden files: after an intended change, set `VI_TUNE_UPDATE_GOLDEN=1`
  (`test_tune_orchestrator_golden`) or `VI_GPU_XLAT_UPDATE_GOLDEN=1` (`test_hlsl_golden`), run the
  test once and review the diff.
- `test_procctl_power_mode_readonly` changes the system power mode only with
  `VI_TEST_ALLOW_POWER_MODE=1` (owner opt-in); otherwise that case skips inside a passing test.

## 3. Running `vi_tune`

`vi_tune` measures settings from outside a game. It changes only the game's own settings files and
launch options, plus, when you ask for them, limited-rights process settings, the power mode and
background shaping. It captures frame times through ETW (for the stand-in renderer, optionally from
the renderer's own frame log) and restores every change after each run.
`build/release/bin/vi_tune.exe --help` prints the full usage. Commands:

| Command | What it does |
|---|---|
| `doctor [--json] [--strict] [--capture etw\|inproc\|auto]` | readiness report with fix-it text: capture privilege, elevation, AC power, power mode, HAGS, displays, WSL VM, Defender activity, OneDrive, pending journal, other capture sessions, Graphics Tools, PresentMon, ISA XML, stand-in renderer; `--strict` exits 1 when the requested capture mode (default `etw`) is blocked |
| `games list` / `games show <id> [--json]` | manifests in `config/games/`, learned overlays, every knob with its provenance, the benchmark and its frame window (`benchmark.window`) |
| `plan <game> [--set k=v]... [--knob k=v1,v2]... [--plan ofat\|grid\|halving] [--reps N] [--shape] [--power-mode M] [--json]` | exact settings diff and sweep plan, with run count, time estimate and statistical power; applies nothing (always a dry run: `--dry-run` is accepted and changes nothing) |
| `run <game> [--set k=v]... [--proc k=v]... [--frames N \| --seconds S] [--warmup N] [--capture auto\|etw\|inproc] [--launch-mode L] [--shape] [--power-mode M] [--out DIR] [--json]` | one measured run, then everything is restored |
| `sweep <game> --knob k=v1,v2... [--plan ofat\|grid\|halving] [--reps N] [--budget-min M] [--objective smoothness\|latency\|efficiency\|cadence_lock] [--latency-limit-ms X] [--seed S] [--out DIR] [--json]` | paired, repeated runs and a ranked report; also takes the `run` options |
| `sweep <game> --resume DIR` | continues a stopped sweep (the directory holds its spec); refuses (exit 2) when the driver, HAGS or the refresh rate has changed since the sweep started |
| `report <dir> [--json]` | regenerates `report.json`, `report.md` and `results.csv` from a sweep journal |
| `recover [--dry-run] [--discard ID]` | restores every pending undo-journal entry; `--discard` asks you to type `discard <id>` and journals the acknowledgement |
| `learn <game> [--root DIR]... [--observe-seconds S] [--skip-process] [--skip-settings]` | read-only; watches you start the game and change one setting at a time, then proposes `config/games/<game>.local.json` (git-ignored) |

A global `--games-dir DIR` before the command replaces `config/games`. Process knobs for `--proc`
(and `--knob proc.<key>=...`): `cpu_sets=unset|p|e|all`, `priority=normal|above_normal|high`,
`qos=system|high|eco`, `timer_resolution=system_managed|always_honor|allow_ignore`,
`memory_priority=0..5`. They are applied through a process handle whose access tier is capped by
the game's anti-cheat policy (`games show` prints the cap; kernel anti-cheat allows at most T2).
Power-mode changes (`--power-mode best_efficiency|balanced|best_performance`) and background
shaping (`--shape`) are off unless you pass them (OA-11); check them first with `plan`.

Example on the in-tree stand-in renderer. `plan` applies nothing; this is its real output on this
machine (2026-12-11), showing that a three-value sweep of one knob needs 7 paired blocks and about
1.5 hours:

```bash
build/release/bin/vi_tune.exe doctor
build/release/bin/vi_tune.exe games show refrender
build/release/bin/vi_tune.exe plan refrender --plan ofat --knob render_scale=0.5,0.75,1
```

```text
DRY RUN - nothing is applied

settings plan for refrender: 0 file(s) written, 0 snapshot(s)
launch: bench (direct)
capture auto: etw available inproc available
process knobs: {}
power mode: unchanged (opt-in: --power-mode)
background shaping: off (opt-in: --shape)
sweep: ofat, 4 configuration(s), 29 planned run(s), ~89 of 120 min
statistics: 3 candidate(s) x 7 paired block(s): smallest sign-flip p = 2/2^7 = 0.015625, smallest Holm-adjusted p = 0.046875 (alpha 0.05) -> can reach alpha
```

The sweep itself opens a borderless, monitor-sized window for every run, so start it only when
the laptop can be left alone (§4):

```bash
build/release/bin/vi_tune.exe sweep refrender --plan ofat --knob render_scale=0.5,0.75,1 --capture etw
build/release/bin/vi_tune.exe report "<sweep directory printed by sweep>"
```

Where things go: sweep directories default to
`%LOCALAPPDATA%\studious-palm-tree\tune\runs\<game>-<UTC time>` (a single `run` adds `-run`); the
undo journal lives in `%LOCALAPPDATA%\studious-palm-tree\journal` and settings backups in
`...\tune\backups`. Set `VI_DATA_DIR` to move the whole data directory.

Ctrl+C asks the sweep to finish the current run, restore everything and stay resumable; the
command it prints (`vi_tune sweep <game> --resume <dir>`) continues it. Closing the console cannot
be deferred: run `vi_tune recover` afterwards. `run` and `sweep` refuse to start while undo-journal
entries are pending (exit 6).

Exit codes: 0 ok, 1 failure, 2 usage, 3 game running, 4 manifest invalid, 5 capture unavailable,
6 pending journal, 7 elevated launch refused, 8 all runs invalid.

For a real game, start with `learn` (the GTA V manifests ship 0 writable knobs until learn mode has
confirmed them on this machine). Release-day steps for GTA VI: `docs/GTA6_PC_RELEASE_PLAYBOOK.md`.

## 4. Measurement campaign

The campaign script `tools/campaign/run_campaign.py` runs the design's measurements M1–M8 and M10
in one command that takes about an hour. Most use the stand-in renderer; M1 re-runs `hw_probe` and
M3 measures the telemetry sampler on an idle desktop. The script's options, the rules for
publishing a run in `docs/measurements/` and the output format are in `docs/measurements/README.md`.
M9 (the GTA V Enhanced rehearsal) stays manual and optional (OA-7).

Quiet-machine protocol (OA-6), for every session:

1. AC power, lid open, a fixed power mode that is recorded with the results.
2. `wsl --shutdown` beforehand; all other apps closed (editor, browser, chat); no Defender scan
   running.
3. About 10 minutes idle before the first measurement.
4. Archive `vi_tune doctor --json` with the results.

A run taken while other apps are open is labelled **NOT QUIET**, with the reasons, and is never
published as a result. The owner starts the script when the laptop can be left alone for about an
hour.

## 5. Maintenance

### 5.1 Visual Studio and the toolchain check

The installed MSVC header found corrupt on 2026-12-09 was replaced by the owner on 2026-12-10 with
the SHA-256-verified official copy; the project-local overlay is retired. The committed report
`security/TOOLCHAIN_INTEGRITY.json` records 303 identical headers and 0 corrupt ones, and
`devenv.py --print` shows no overlay (checked 2026-12-11). Full history:
`security/DEPENDENCY_AUDIT.md` §2.

After any Visual Studio update or repair, re-run the check:

```bash
.venv/Scripts/python.exe -I tools/security/toolchain_integrity.py      # optional: --channel URL
```

It downloads Microsoft's `Microsoft.VC.<major>.<minor>.CRT.Headers.base` package from the VS 18
channel manifest, verifies its SHA-256, compares every installed STL/CRT header and rewrites
`security/TOOLCHAIN_INTEGRITY.json`; exit 2 means a corrupt header. Only then does it write official
copies of the corrupt files to `build/toolchain_overlay/msvc_include/`, which `devenv.py` puts first
on `INCLUDE` with a warning on every use (and ignores if it was made for another toolset). Never
edit the Visual Studio installation from the project. Known issue: a Visual Studio *repair* still
fails on this Insider build, in the installer itself (`System.OverflowException` on the
`Microsoft.VisualStudio.TestTools.TestPlatform.IDE` package).

### 5.2 Driver updates

The GPU driver changes behaviour the project depends on (shader model, wave sizes, groupshared
limits, frame-type ETW events, the IGCL `ControlLib.dll`). After an update:

```bash
build/release/bin/vi_telemetry_probe.exe --env            # umd_version: the installed driver
build/release/bin/vi_telemetry_probe.exe --list-sources   # is IGCL still accepted?
build/release/bin/hw_probe.exe --out build/hw_probe_after_driver.json   # never the committed profile
```

Compare the scratch profile with `config/hardware_profile.json`, then run the full gate (§2).

Re-test the Intel shader-compiler miscompile that `b2_backend` works around with salted
loop-carried writes (`docs/PHASE1_DESIGN.md`, wave-3/4 notes):

```bash
build/release/bin/vi_gpu_xlat.exe translate tests/gpu_corpus/out/k07_nested_loop_divergent.o \
  --kernel k07_nested_loop_divergent --out build/k07.hlsl --run --seed 1 --no-salt --dxc-opt -O3
```

"GPU DIFFERS FROM the interpreter" (exit 1) means the driver bug is still there. Seen on UMD
32.0.101.8860 during the wave-4 integration and again on 2026-12-11.
If a new driver passes, record it in `STATE.md`; the workaround stays until a code change removes
it.

`hw_probe --only cpu|gpu|gpu_ext|phase1` merges one section into an existing `--out` file and
records `partial_updates.<section>`. The committed profile is regenerated only on a quiet machine
(campaign M1), and `config/hardware_profile.json` and `docs/HARDWARE_PROFILE.md` always together (a
Python test checks that one is the rendering of the other):

```bash
build/release/bin/hw_probe.exe
.venv/Scripts/python.exe -I tools/hw_probe/host_inventory.py
.venv/Scripts/python.exe -I tools/hw_probe/render_profile.py
```

`host_inventory.py` lists the WSL distributions with `wsl.exe -l -v`. `--no-wsl` skips that step and
records the list as not probed; the campaign and agent-run refreshes always pass it.

### 5.3 Dependency bumps (`tools/fetch_deps.py`)

1. Change the version (or tag) in `config/deps.manifest.json`.
2. Fetch only that artifact: `.venv/Scripts/python.exe -I tools/fetch_deps.py --only <id>`
   (`--only` and `--skip` are substring filters; `--force` re-extracts).
3. Review the `config/deps.lock.json` diff: registry digest, Authenticode signers of every PE file,
   Defender result.
4. Update the table in `security/DEPENDENCY_AUDIT.md` §1 and, if a licence or component changed,
   `THIRD_PARTY_NOTICES.md`.
5. Clean rebuild and the full gate (§2). The Agility SDK version (`D3D12_SDK_VERSION`) is read from
   the new header at configure time (`cmake/ViDeps.cmake`).

The AMD ISA XML is the exception: AMD publishes no digest, so its sha256 is pinned on first fetch
and every later fetch must reproduce it. A re-published archive is never re-pinned automatically:
read its licence, then update `expect_name` and `expect_length` in the manifest and delete its lock
entry before fetching (`security/DEPENDENCY_AUDIT.md` §5.4). Re-run the decoder tests.

### 5.4 PresentMon bumps (`src/capture`)

PresentMon is a promoted source tree, not a `fetch_deps` artifact, and its version is pinned in
three places: the constants `PINNED_TAG` / `PINNED_COMMIT` in `src/capture/tools/pm_subset_lock.py`,
the lock `config/pm_subset.lock.json`, and the citations in `src/capture/pm_adapter/pm_session.cpp`
and `strings.cpp`. A bump:

1. Clone the new tag into quarantine (command in §1.1 with the new `--branch`), audit with
   `--defender`, review every finding; deleting any file to clear a HIGH finding needs the owner's
   approval, as OA-1 did for the two `Tools/*.exe`.
2. Move the current `third_party/GameTechDev__PresentMon` aside (promotion refuses an existing
   destination), then `audit_repo.py promote GameTechDev__PresentMon`.
3. Update `PINNED_TAG` / `PINNED_COMMIT`, run
   `.venv/Scripts/python.exe -I src/capture/tools/pm_subset_lock.py --update` and review the lock
   diff together with the upstream changes to those files. CMake configure stops with an error
   when a staged file does not match the lock.
4. Re-check the adapted code against the new upstream (`pm_session.cpp`: console `OutputThread.cpp`,
   `CsvOutput.cpp`, `MainThread.cpp`; `strings.cpp`: `CsvOutput.cpp`), the IGCL layout checks in
   `src/telemetry/igcl.cpp` against the new `igcl_api.h`, and the end-of-trace release in
   `PmSession::release_deferred_at_end()` against the new `PresentMonTraceConsumer.cpp`.
5. Full gate (§2): `test_capture_gold_etl` replays the 6 gold ETLs against the console's CSVs, and
   the OA-4 tests check live capture. Record the new pin in `security/DEPENDENCY_AUDIT.md` and
   `THIRD_PARTY_NOTICES.md`.

`pm_subset_lock.py --check` verifies the staged subset without changing anything.

## 6. Inputs and where they go

| Input | Put it in | What happens | Notes |
|---|---|---|---|
| Binaries you are entitled to analyze (your own builds, homebrew, test ELF/PE, open-source game builds) | `dumps/raw/` (any sub-folders) | `tools/ingest_dump/ingest_dump.py` runs a Defender scan, hashes (SHA-256), identifies formats, parses ELF/PE headers and flags encrypted containers, writing to `dumps/analysis/` | never modified; git-ignored. **Not for leaked builds or titles you intend to port** (`docs/SCOPE_AND_LEGAL.md`). Optional `--verify <file>` checks `<hex>  <relpath>` lines (paths relative to `--root`) |
| Public documentation archives (`.zip` of Markdown, HTML or text, such as Microsoft Learn exports or specs) | `ref_docs_local/inbox/` | `tools/ingest_ref_docs/ingest_ref_docs.py --zip` scans with Defender, extracts text files only (zip-slip and zip-bomb safe) into `ref_docs_local/sources/` and indexes them in SQLite FTS5 | confidential console-SDK documents (GDKX, PS4/PS5 SDK) are **refused** by design |
| Public document trees already on disk (such as `third_party/_quarantine/microsoft__DirectX-Specs`) | — | `ingest_ref_docs.py --dir <path> --name <name>` indexes them in place | query with `tools/ingest_ref_docs/query.py` |

```bash
.venv/Scripts/python.exe -I tools/ingest_dump/ingest_dump.py --root dumps/raw
.venv/Scripts/python.exe -I tools/ingest_ref_docs/ingest_ref_docs.py --zip ref_docs_local/inbox/<file>.zip --name <name> --provenance public
.venv/Scripts/python.exe -I tools/ingest_ref_docs/ingest_ref_docs.py --list
.venv/Scripts/python.exe -I tools/ingest_ref_docs/query.py "ExecuteIndirect" -n 10
build/release/bin/vi_recomp.exe info <binary>      # then: disasm / cfg / scan / lift / patch-plan
```

Details of every flag, limit and exit code: `security/README.md` §2–§3.
