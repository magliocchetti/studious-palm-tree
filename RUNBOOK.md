# RUNBOOK

## 1. Inputs and where they go

| Input | Drop it here | What happens | Notes |
|---|---|---|---|
| Binaries / data you are entitled to analyze (your own builds, homebrew, test ELF/PE, open-source game builds) | `dumps/raw/` (any sub-folders) | `tools/ingest_dump/ingest_dump.py` Defender-scans, SHA-256s, classifies formats, parses ELF/PE metadata, flags encrypted containers → `dumps/analysis/` | Never modified. Git-ignored. **Not for leaked builds or commercial titles you intend to port** (`docs/SCOPE_AND_LEGAL.md`). Optional checksum file: `dumps/raw/SHA256SUMS` (`<hex>  <relpath>`). |
| Public documentation archives (`.zip` of Markdown/HTML/text — e.g. Microsoft Learn exports, specs) | `ref_docs_local/inbox/` | `tools/ingest_ref_docs/ingest_ref_docs.py --zip <file>` Defender-scans, extracts text-only (zip-slip/zip-bomb safe) into `ref_docs_local/sources/`, indexes into SQLite FTS5 | Confidential console-SDK docs (GDKX, PS4/PS5 SDK) are **refused** by design. |
| Public doc trees already on disk (e.g. `third_party/DirectX-Specs`) | — | `ingest_ref_docs.py --dir <path> --name <name>` | Query: `tools/ingest_ref_docs/query.py "<terms>"` |

Commands (from the repo root):

```bash
.venv/Scripts/python.exe -I tools/ingest_dump/ingest_dump.py --root dumps/raw
.venv/Scripts/python.exe -I tools/ingest_ref_docs/ingest_ref_docs.py --zip ref_docs_local/inbox/<file>.zip --name <name>
.venv/Scripts/python.exe -I tools/ingest_ref_docs/query.py "ExecuteIndirect" -n 10
build/release/bin/vi_recomp.exe info <binary>      # then: cfg / scan / disasm / lift
```

## 2. What `CONTINUE` does

**Phase 1:** `CONTINUE` runs the **next wave** of `docs/PHASE1_DESIGN.md` (which wave: `STATE.md`
§"Next"), following design rule R8: implement in parallel on disjoint owned paths → independent
adversarial review → integrate → full gates → `STATE.md` → commit + push → **stop and report**.
Wave gates (all must pass before a wave closes):

```bash
.venv/Scripts/python.exe -I tools/devenv.py -- cmake --preset release
.venv/Scripts/python.exe -I tools/devenv.py -- cmake --build build/release --clean-first   # 0 warnings
.venv/Scripts/python.exe -I tools/devenv.py -- ctest --test-dir build/release --output-junit junit_wN.xml
.venv/Scripts/python.exe -I tools/ci/check_must_run.py --junit build/release/junit_wN.xml --wave WN --cumulative
.venv/Scripts/python.exe -I -m pytest tests/python -q
.venv/Scripts/python.exe -I tools/gpu_corpus/build_corpus.py --check   # gfx1030 corpus hashes (no WSL needed)
```

`check_must_run` fails the wave if any listed test is missing, skipped (exit 77), not run, disabled or
failed (`config/must_run.json`). Regenerating the corpus (`build_corpus.py --build`) needs WSL with
clang-18; run `wsl --shutdown` afterwards before any benchmark.

**Phase 0 (historical):** `CONTINUE` resumed the **title-agnostic** roadmap (`docs/ROADMAP.md`).
Each iteration followed the loop below and ended with a commit + `STATE.md` update. It does **not**
start any game-specific port.

```text
Analyze ──► Implement ──► Build ──► Test (unit + differential) ──► Run probes/benchmarks ──► Review ──► Commit
   ▲                                                                                              │
   └──────────────────────────────── STATE.md "Next" list ◄──────────────────────────────────────┘
```

Gates per iteration: green `devenv.py build release`; `pytest tests/python` green; no new
`/W4` warnings in project code; any performance claim backed by a `hw_probe` / PIX / PresentMon
measurement on AC power; dependency changes go through `fetch_deps.py` or quarantine → audit → promote.

## 3. Maintenance

* **Repair Visual Studio** (Installer → Visual Studio Community 2026 → More → Repair), then run
  `tools/security/toolchain_integrity.py`; when it reports 0 corrupt files delete
  `build/toolchain_overlay/` (devenv stops warning).
* Driver updates: re-run `hw_probe` and diff `config/hardware_profile.json` (SM level, Work Graphs,
  LinAlg support are driver-dependent). Also re-test the Intel shader-compiler miscompile that
  `b2_backend` works around (salted loop-carried writes):
  `build/release/bin/vi_gpu_xlat.exe translate tests/gpu_corpus/out/k07_nested_loop_divergent.o --kernel k07_nested_loop_divergent --out k07.hlsl --run --seed 1 --no-salt --dxc-opt -O3`
  — "GPU DIFFERS FROM the interpreter" means the driver bug is still there (UMD 32.0.101.8860).
* `hw_probe --only <section>` merges into an existing `--out` profile (it records
  `partial_updates.<section>`); always pass `--out` to a scratch path unless you are deliberately
  refreshing the committed profile, and regenerate `config/hardware_profile.json` and
  `docs/HARDWARE_PROFILE.md` together (a python test checks they match).
* Dependency bumps: edit `config/deps.manifest.json`, run `fetch_deps.py`, review the lock diff.
* PresentMon bumps (`src/capture`): re-clone the new tag through quarantine → audit → promote, then
  `.venv/Scripts/python.exe -I src/capture/tools/pm_subset_lock.py --update`, review the
  `config/pm_subset.lock.json` diff, and re-run `test_capture_gold_etl` (6 gold ETLs vs console CSVs).
  `pm_subset_lock.py --check` verifies the staged subset without changing anything.
* Run the test suite **unelevated**: `procctl` child-spawning cases skip when elevated, and the
  OA-4-gated `test_capture_live` passes only once the account is in *Performance Log Users*.
