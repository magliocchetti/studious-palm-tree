# studious-palm-tree

**A measured, automatic "best game settings for this exact laptop" tool — plus a small technical
showcase of console-to-PC translation techniques — built for one thin-and-light machine.**

Target machine: Core Ultra 7 258V (4 P-cores + 4 LP E-cores), Intel Arc 140V integrated graphics
(Xe2), 32 GB shared memory, 1920×1200 60 Hz panel, Windows 11. Every hardware number used in this
repository is measured on that machine (`config/hardware_profile.json` → `docs/HARDWARE_PROFILE.md`).

> **Status: parked until the official PC release of GTA VI.** The measurement, telemetry and
> process-control layers, the stand-in renderer and the tuning engine are built and tested; see
> `STATE.md` for what is done, the real test evidence, and what is deliberately left for later.
> The step-by-step plan for release day is in `docs/GTA6_PC_RELEASE_PLAYBOOK.md`.

## What it does (Track A — `vi_tune`)

Instead of guessing graphics settings by hand, `vi_tune` runs a repeatable scene again and again,
changes one thing at a time and **measures** the result from outside the game:

- frame times (smoothness, 1 % / 0.1 % lows, frame pacing) through Windows event tracing, using a
  hash-locked subset of Intel's MIT-licensed PresentMon;
- package / GPU power, energy, clocks, GPU engine load and battery drain — all without admin rights;
- safe, limited-rights process tuning (which cores the game runs on, priority, power throttling,
  memory priority, power mode), where **every change is journaled before it is applied** and can be
  undone, even after a crash.

Paired, repeated runs and proper statistics (Hodges–Lehmann shift with exact confidence interval,
Holm correction, a noise floor) separate real improvements from noise. The result is a report and
an optional, reversible "apply these settings". It never injects into a game, never reads or
writes game memory, and never touches anti-cheat; games are configured only through their own
settings files and launch options.

It is validated first on an in-tree D3D12 stand-in renderer (`src/refrender`), then on GTA V
Enhanced if owned, and is meant for GTA VI's official PC release — a new game needs a new manifest
(`config/games/`), not new code.

## What it is not

- **Not a way to play console games on PC.** No leaked or pirated builds, no NDA SDK material, no
  decryption or DRM circumvention — ever (`docs/SCOPE_AND_LEGAL.md`).
- **Not a performance miracle.** It finds the best this hardware can do; it cannot add GPU power.

## Track B — console-translation showcase

PS5 and Xbox Series consoles use x86-64 CPUs and AMD RDNA2 GPUs. Track B demonstrates, on inputs
created in this repository, the two core techniques emulators and ports rely on:

- **B1:** an x86-64 binary toolkit — loaders, decoder, CFG, a C++ lifter, and a patcher that
  replaces AMD-only instructions with bit-exact Intel-compatible sequences (SSE4a, RCP/RSQRT, …),
  checked against randomized CPU states;
- **B2:** an RDNA2 shader decoder driven by AMD's public machine-readable ISA specification, tested
  against a corpus of original GPU kernels compiled with open-source clang for gfx1030.

Established projects (shadPS4, RPCS3, Xenia, XenonRecomp, N64Recomp, …) solve these problems at
full scale; this is a compact, heavily tested study of the same ideas. GPL projects were read for
ideas only; no copyleft code is used.

## Build and test

Everything runs through an environment wrapper that injects MSVC, a NuGet-hosted Windows SDK and
pinned dependencies (no admin rights needed):

```bash
.venv/Scripts/python.exe -I tools/fetch_deps.py                    # hash/signature-verified deps
.venv/Scripts/python.exe -I tools/devenv.py build release          # configure + build + ctest
.venv/Scripts/python.exe -I -m pytest tests/python -q
.venv/Scripts/python.exe -I tools/ci/check_must_run.py --junit build/release/<junit>.xml --wave W2 --cumulative
```

The must-run gate fails a milestone if any required test is missing, skipped, not run or failed —
a test can never pass by skipping.

## Repository layout

| Path | Contents |
|---|---|
| `src/core`, `src/runtime`, `src/gpu`, `src/gpu_ext` | shared foundation: JSON/CSV/hashing/undo journal, CPU topology and scheduling, D3D12 device/UMA/PSO/XeSS/DirectStorage probes |
| `src/capture`, `src/telemetry`, `src/procctl`, `src/tune` | Track A: frame-time capture, telemetry, process control, tuning engine |
| `src/refrender` | the D3D12 stand-in renderer used to validate Track A |
| `src/recompiler`, `src/gpu_xlat` | Track B: x86-64 toolkit and patcher, RDNA2 decoder |
| `tools/` | `vi_tune` CLI, `hw_probe`, dependency fetcher, environment wrapper, CI must-run gate, gfx1030 corpus builder (the `vi_capture`, `vi_telemetry_probe` and `vi_recomp` CLIs live next to their components under `src/*/tool`) |
| `tests/` | C++ unit/integration tests, Python tests, the gfx1030 kernel corpus |
| `security/` | quarantine audit tool, dependency audit and its log |
| `docs/` | architecture, Phase 1 design (with adversarial critique), research digest, knowledge index |

## Engineering practices

- Every component was implemented, then **independently and adversarially reviewed**, then
  integrated with a clean rebuild (0 compiler warnings at `/W4`) and the full test suite.
- Third-party source goes through quarantine → static audit → Defender scan → promotion; binaries
  come only from official vendor channels with verified hashes and signatures.
- No hardware number without a measurement or a citation; no API used without checking the real
  header.

## Licence

- **Code:** Apache License 2.0 (`LICENSE`). Redistributions must keep the attribution in `NOTICE`.
- **Documentation and measurement data** (`docs/`, the Markdown files): CC BY 4.0 — reuse with credit.
- **Citing:** see `CITATION.cff` (GitHub shows it as "Cite this repository").
- **Third-party components:** `THIRD_PARTY_NOTICES.md`.

Copyright 2026 Giovanni Magliocchetti ([@magliocchetti](https://github.com/magliocchetti)).
GTA, Grand Theft Auto and Rockstar Games are trademarks of their respective owners; this project is
not affiliated with or endorsed by them and contains no game assets or data.
