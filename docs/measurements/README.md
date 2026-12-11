# Measurements — format of the published campaign results

This directory holds the results of the Phase 1 measurement campaign (`docs/PHASE1_DESIGN.md`, component
`campaign`, wave 5). Each file pair is written by one command and only by it:

```bash
.venv/Scripts/python.exe -I tools/campaign/run_campaign.py --publish
```

Nothing here is typed by hand. A number that is not in a published file was not measured.

## When a result is published

`--publish` copies a run's `summary.md` and `summary.json` here as `<date>_<run id>.md` / `.json` (for example
`2026-12-20_campaign-20261220-021500Z.md`). It refuses with exit code 3, and says why, unless **all** of these hold:

- the run is **QUIET**: the read-only preflight found no reason against a quiet machine (OA-6: AC power, battery saver
  off, no interactive or heavy apps such as VS Code, browsers, Teams, Outlook, Zoom, build tools or the WSL 2 VM, no
  Defender scan according to `vi_tune doctor`, at least 10 minutes of idle wait, low system CPU use during that
  wait), and no such app started during the run. Anything the preflight cannot read (process list, power state,
  doctor, Defender check) counts against QUIET;
- it is a full run, not `--quick` (a quick run is a **SMOKE** test with tiny frame counts and 2 blocks);
- no measurement has status `failed`, and the run was not stopped with Ctrl+C;
- the git working tree was clean at the start (the results map to one commit) and no tool in `build/release/bin`
  is older than the sources it is compiled from (per tool, `BINARY_SOURCES` in
  `tools/campaign/campaign_lib/cli.py`: an incremental build relinks only the tools an edit reaches);
- the text contains no user name and no absolute user path.

A run that publishes also regenerates the hardware profile from its M1 measurement:
`config/hardware_profile.json` (copied from the run) and `docs/HARDWARE_PROFILE.md`
(`tools/hw_probe/render_profile.py`).

## Run directory (never committed)

Raw output stays in `runs/campaign/<run id>/` (git-ignored). Every number in a summary names the raw file it was
read from, relative to that directory:

| Path | Content |
|---|---|
| `campaign.log` | console log of the run (paths redacted) |
| `preflight/` | `doctor.json` (`vi_tune doctor --json`), `telemetry_env.json` (`vi_telemetry_probe --env`), `git.json`, `binaries.json` (timestamps, sizes, SHA-256), `power_status.json`, `quiet.json` (the verdict and its reasons) |
| `M<n>/` | per-measurement raw files, tool logs (`logs/*.stdout.txt`, `*.stderr.txt`) and `record.json` |
| `games/refrender.json` | the copy of `config/games/refrender.json` that every `vi_tune` call uses: launch arguments plus `--no-activate` |
| `data/` | `VI_DATA_DIR` of every child: the renderer settings and `vi_tune`'s undo journal live here, never in the owner's data directory |
| `summary.json`, `summary.md` | the files that `--publish` copies |

## summary.json

```text
schema            "studious-palm-tree/campaign_summary/1"
run_id            "campaign-YYYYMMDD-HHMMSSZ" (UTC start)
mode              "full" | "quick"
banner            "QUIET" | "NOT QUIET" | "SMOKE"
started_utc, ended_utc, stopped_by_owner
options           {only, idle_minutes, allow_power_mode, publish}
quiet             {quiet, reasons[], caveats[], noisy_processes{category: {image: count}}, idle_minutes, idle_cpu_busy}
repo              {git_commit, dirty, dirty_files}
binaries[]        {name, mtime_utc, size, sha256, newest_own_source}; binaries_stale; newest_source {path, mtime_utc}
environment       {os_version, driver, adapter, hags, ac_online, effective_power_mode, displays}
measurements[]    one record per measurement (below)
```

Each record:

```text
id, title         "M1".."M10"
status            measured | skipped | failed | not_measurable
quiet             the run's final quiet verdict
started, ended    UTC
commands[]        {argv (paths as <run>, <bin>, <repo>, <home>), exit_code, seconds}
results           measurement-specific values (below); paired comparisons carry
                  {diffs_b_minus_a[], pairs, hodges_lehmann {n, shift, lo, hi, c, confidence, interval},
                   sign_flip_p, min_attainable_p, median_a, median_b}
raw_files[]       run-relative paths
notes[]           caveats, methods, reasons
```

`not_measurable` means the question cannot be answered with the existing tools (the reason is in `notes` or in the
sub-result); it is never filled with an invented method. A record with several questions (M7's sub-questions, M8's
two window modes) is `failed` as soon as one of them failed, so `--publish` cannot hide a partial failure.

## The measurements

| Id | What | Method (existing tools only) |
|---|---|---|
| M1 | Hardware profile; the FMA anomaly in `STATE.md` (single-thread AVX2 FMA: P-core 47 vs LP-E 84 GFLOPS) | `hw_probe --out <run>/M1/hardware_profile.json` (benchmarks on), `host_inventory.py --no-wsl --profile` (never starts `wsl.exe`; the WSL list is recorded as not probed), `render_profile.py`; `--quick` runs `hw_probe --only cpu` |
| M2 | Capture overhead | paired blocks, A = `vi_tune run refrender --capture inproc`, B = `--capture etw`; B − A of the app-cadence 1 % low (refrender's own `frames_inproc.csv` in both arms), package W (vi_tune's telemetry window) and `vi_tune.exe` CPU time |
| M3 | Telemetry overhead | paired blocks on an idle desktop, A = `vi_telemetry_probe --no-igcl --no-pdh --no-battery` (EMI only), B = the full sampler; B − A of package W and probe CPU time |
| M4 | Null-workload noise floor | `refrender` null scene at vsync 1, 6 × 3600 frames: pooled app-cadence 1 % low, display-interval hitches, repeated-vblank gaps (in-process DXGI frame statistics) |
| M5 | Does ETW see Intel XeSS-FG frames? | `vi_tune run refrender --set frame_gen=on --set xell=on --capture etw`: FrameType counts in its `frames.csv` vs refrender's `fg_frames_presented` |
| M6 | RAPL PP1 vs IGCL GPU energy | `vi_tune run --capture inproc` at several `shading_iterations` levels; per-level medians and Spearman ρ against the level; a source "tracks the load" when its per-level median rises strictly with the level (ρ over all runs cannot be the test: replicated levels cap it below 1, 0.956 for 3 levels × 2 reps) |
| M7 | procctl questions | CPU-set experiment in a helper process (`tools/campaign/cpuset_probe.py`: retargeting of existing threads, new threads, child inheritance); Game Mode flags of a *foreground* app: not measurable (the campaign never takes the focus); power-mode set without elevation: only with `--allow-power-mode` (OA-11), by setting the current mode again through `vi_tune` |
| M8 | HAGS and present modes | HAGS from `vi_tune doctor`; PresentMode counts of `vi_tune run --capture etw` in a window and borderless |
| M9 | GTA V Enhanced rehearsal | never automated (OA-7): recorded as skipped with the manual steps |
| M10 | First refrender sweep, smoothness objective | `vi_tune sweep refrender --plan ofat --knob max_frame_latency=1,2`; `report.md` archived, plus a re-analysis that waives only the foreground gate |

## Statistics

Paired comparisons use the same estimators as `vi_tune` sweeps (`src/tune/stats.cpp`): the Hodges–Lehmann shift
(median of the Walsh averages) with the exact distribution-free interval at the largest achievable confidence
≤ 95 % (6 blocks: [W(2), W(20)] at 93.75 %), and the exact two-sided sign-flip p (6 blocks: smallest attainable
p = 2/64). Arm order alternates per block (A,B then B,A). Frame-time lows follow
`src/core/include/vi/core/frame_stats.h` ("1 % low" = 1000 / mean of the slowest ⌈1 % of n⌉ frame times)
and are flagged insufficient below 20 tail frames; an insufficient 1 % low is left out of a paired comparison,
as in `vi_tune`'s smoothness objective.

## Known limits of the method

- The renderer window never takes the focus (owner rule), so `vi_tune`'s foreground gate fails every run it launches;
  the campaign reads the numbers from the run summaries and says so. M10's re-analysis waives that gate only.
- Per-core-class CPU time (the LP-E share of the capture's CPU time) is not measurable with the existing tools.
- The capture CSV's FrameType merges PresentFrameType and FlipFrameType, so M5 cannot tell which event carried
  `Intel_XEFG`.
- Extra displays at another refresh rate change DWM composition timing; `vi_tune doctor` reports them and the
  preflight lists them as a caveat (on 2026-12-11 it saw three: the 60 Hz primary and two at 100 Hz,
  `EnumDisplaySettingsW`, `preflight/doctor.json` of that day's smoke run).
