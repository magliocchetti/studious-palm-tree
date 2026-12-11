# GTA VI PC release-day playbook

This is the step-by-step plan for the day GTA VI's official PC version comes out. It is for the
project owner and for anyone with the same kind of laptop (Core Ultra 7 258V, Arc 140V, 1920×1200
60 Hz panel) who wants `vi_tune` to find good settings for that machine by measuring them instead of
guessing.

What you get, concretely: say you want to know whether lowering one graphics setting makes the game
smoother on this laptop. `vi_tune` writes that setting into the game's own settings file, asks you to
play the same short route several times with and without the change, in an order it randomizes,
and then reports whether the slowest 1 % of frames got faster by more than the run-to-run noise, or
that it cannot tell. Every change it made is undone after each run.

> **Status (2026-12-11).** No official PC version of GTA VI has been announced
> (`docs/SCOPE_AND_LEGAL.md`, `docs/KNOWLEDGE_INDEX.md`). Nothing in this playbook has run against
> GTA VI. Its store, executable name, settings file, settings format and anti-cheat are unknown, so
> its manifest starts empty; on release day cited sources and learn mode fill it in. The `vi_tune`
> steps were validated on the in-tree stand-in renderer (`STATE.md`). The path a real game takes
> (you start it from its launcher, `vi_tune` measures a timed window while you play) has so far run
> only against test fakes. The optional GTA V Enhanced rehearsal (section 1.3) would be its first
> real run.

Conventions: commands run in Git Bash from the repository root, from an **unelevated** terminal.
Define the short name once per shell:

```bash
alias vi_tune=build/release/bin/vi_tune.exe
```

`<...>` marks a value you fill in. **Decision** marks a step where a person has to choose; `vi_tune`
cannot make that choice for you.

## 0. What this does and does not do

`vi_tune` works from outside the game. The table lists what it touches and what it never does
(sources: `tools/vi_tune/cli.h`, `src/tune/include/vi/tune/adapter.h`,
`src/procctl/include/vi/procctl/procctl.h`).

| It does | It never does |
|---|---|
| Measure frame times through Windows event tracing (ETW), with a hash-locked subset of Intel's MIT-licensed PresentMon, plus package power and other telemetry, all without running as administrator (live ETW needs the one-time group membership OA-4, section 1.1) | Inject code, load a DLL into the game, put files in the game folder, read or write game memory, or attach a debugger (process rights such as `VM_READ`, `VM_WRITE` and `CREATE_THREAD` are statically forbidden) |
| Write only the game's own settings files that the manifest declares and learn mode confirmed; each file is journaled and backed up before the write and restored after every run | Write a settings file or knob whose provenance is `documented` or `unverified` (an `unverified` file is not even read) |
| With explicit flags and after showing a dry run: change the Windows power mode (`--power-mode`), and move your other programs to the efficiency cores with EcoQoS (`--shape`). Both are off by default | Start a title with kernel anti-cheat as its own child process: the manifest loader rejects direct launch modes for such titles. The GTA VI template has only a `manual` launch mode (the GTA V manifests add an `online` mode that is forbidden for sweeps), so you start the game from its launcher. Launch options are your choice in the launcher; `vi_tune` passes none |
| Only when you ask for it (`--proc`, `--knob proc.cpu_sets=...`): set one property of the game process, its default CPU sets, the only process setting allowed for an anti-cheat title (tier T2) | Hold a handle on an anti-cheat game for the whole run: it finds the process by Toolhelp polling, opens only brief limited-rights handles (query-limited, plus set-limited for CPU sets), and detects the exit by polling |
| Ask the game to close at the end of a run (a window close message) and, if it is still running after 30 s, ask you to quit it | Use an online mode: sweeps are single-player only. A launch mode marked `forbidden_for_sweeps` can never be selected (GTA V's online mode is marked so); staying out of online play is your job, because `vi_tune` cannot see which mode you entered |

Whether an anti-cheat system reacts to an external ETW consumer, to Toolhelp polling or to
limited-rights handles is unverified (`docs/PHASE1_DESIGN.md` §5). Stop at the first warning, kick
or ban notice.

Legal boundaries (`docs/SCOPE_AND_LEGAL.md`; the non-affiliation notice is in `NOTICE`):

- Use only a copy you legitimately own of the **official PC release**, installed from an official
  store or the publisher's launcher.
- Never use leaked or pirated builds (including the leaked console build that every current "GTA VI
  PC port" is built from), leaked NDA SDK material, code derived from either, or decryption and DRM
  circumvention.
- Nothing from the game enters the repository: no assets, logos, game data, settings files, saves
  or screenshots. Game names appear only as compatibility targets; the project is not affiliated
  with or endorsed by Rockstar Games or Take-Two.
- The publisher's terms of service come first. This playbook does not interpret them: if they
  forbid a step, skip it.

## 1. Before release

### 1.1 Keep the repository building

A parked repository breaks quietly when Windows, the Windows SDK, Visual Studio or the graphics
driver changes. Run the gates after such updates and before release day. `RUNBOOK.md` §2 is the
full gate (it also counts compiler warnings); the short form:

```bash
.venv/Scripts/python.exe -I tools/devenv.py -- cmake --preset release
.venv/Scripts/python.exe -I tools/devenv.py -- cmake --build build/release
# a relative JUnit path lands in build/release/
.venv/Scripts/python.exe -I tools/devenv.py -- ctest --test-dir build/release --output-junit junit_final.xml
.venv/Scripts/python.exe -I tools/ci/check_must_run.py --junit build/release/junit_final.xml \
  --wave W4 --cumulative --gate OA-1 --gate OA-3 --gate OA-4 --gate OA-5
.venv/Scripts/python.exe -I -m pytest tests/python -q
.venv/Scripts/python.exe -I tools/gpu_corpus/build_corpus.py --check
.venv/Scripts/python.exe -I src/capture/tools/pm_subset_lock.py --check
```

W4 is the last wave with a must-run list (`config/must_run.json`). Pass a `--gate OA-n` only for an
owner action you have completed on your machine (`docs/PHASE1_DESIGN.md` §4). On a fresh clone, do
the first-time setup first (`README.md` "Quick start", `RUNBOOK.md` §1). Measuring a game needs
**OA-4** (your account in *Performance Log Users*, then sign out and in): the GTA VI template
captures through ETW only and has no fallback, so without OA-4 `run` and `sweep` exit with code 5.

### 1.2 Graphics driver updates

`RUNBOOK.md` §5.2 is the full procedure; in short:

- Never update the driver during a sweep, and not between a stopped sweep and its `--resume`. Within
  one `vi_tune sweep` invocation a driver, HAGS or refresh-rate change fails the `environment` gate
  for every later run. The sweep directory records these three values when the sweep starts, and
  `--resume` refuses (exit 2) when any of them has changed since, naming it: after a driver update,
  start a new sweep with a new `--out`. A sweep directory from an older `vi_tune` has no such
  record; its `--resume` prints a warning and cannot detect the change.
- After an update, record the installed driver (`umd_version`), run the gates above and write a
  scratch hardware profile to compare with `config/hardware_profile.json`. The committed profile is
  regenerated only on a quiet machine, by campaign measurement M1.

  ```bash
  build/release/bin/vi_telemetry_probe.exe --env
  build/release/bin/hw_probe.exe --out build/hw_probe_after_driver.json   # never the committed profile
  ```

- Re-test the Intel shader-compiler bug that Track B works around (found on UMD 32.0.101.8860,
  `docs/PHASE1_DESIGN.md` wave-3/4 notes). "GPU DIFFERS FROM the interpreter" (exit 1) means it is
  still there:

  ```bash
  build/release/bin/vi_gpu_xlat.exe translate tests/gpu_corpus/out/k07_nested_loop_divergent.o \
    --kernel k07_nested_loop_divergent --out build/k07.hlsl --run --seed 1 --no-salt --dxc-opt -O3
  ```

- Record the driver version, the gate results and the k07 result in `STATE.md`. Whether the driver
  marks XeSS frame generation frames in its ETW events is the open campaign question M5; a run that
  requests frame generation but shows no such frame is tagged `fg_unverified`.

### 1.3 Optional rehearsal on GTA V Enhanced (measurement M9)

The rehearsal runs the exact path GTA VI will take (manual launch, learn mode, timed window, close
request, restore) on a game the owner already owns but has not installed (OA-7, `STATE.md`).
Problems found here are cheaper than problems found on release day. `config/games/gtav_enhanced.json`
ships only sourced facts: BattlEye with kernel driver, manual launch, the online mode forbidden for
sweeps, and three knob leads from PCGamingWiki that stay read-only until learn mode observes them.

1. Install GTA V Enhanced from the store you own it on. **Decision:** whether to turn BattlEye off
   for Story Mode. Title Update 1.69 added a launcher option and the `-nobattleye` argument for
   that (sources in the manifest's notes). You set it in the launcher; `vi_tune` never passes launch
   arguments.
2. Launch once into Story Mode, set the graphics the way you would play, and quit. The current
   values become the baseline of every sweep.
3. Run `vi_tune doctor --strict` and fix what it reports (section 2.2).
4. Learn the process and two or three settings (section 2.4). The settings folder below is the
   manifest's unverified lead; learn mode only reads it. When a diff shows one of the leads
   (`AAType`, `ResScalingType`, `SamplingMode`), name the knob after the lead (`aa_type`,
   `res_scaling_type`, `sampling_mode`). If the changed file is the lead's `settings.xml`,
   `vi_tune` files the knob under the lead's role `primary` without asking, and the observed
   definition replaces the unverified one. If the game keeps its settings in another file, `primary`
   stays the lead's role: give the observed file a new role, for example `observed`. Afterwards set
   the menu back to your values (2.4).

   ```bash
   vi_tune games show gtav_enhanced
   vi_tune learn gtav_enhanced --observe-seconds 180 \
     --root "{KNOWNFOLDER:Documents}/Rockstar Games/GTAV Enhanced"
   ```

5. Dry run, one smoke-test run, then a sweep over one knob with its two learned values. When the
   file's current value is one of the two, that is one candidate, so `vi_tune` chooses 6 blocks and
   12 runs (a third current value makes both learned values candidates: 7 blocks, 21 runs). Use
   only values that learn mode printed:

   ```bash
   vi_tune plan gtav_enhanced --set aa_type=<learned value> --dry-run
   vi_tune run gtav_enhanced --warmup 30 --seconds 90
   vi_tune sweep gtav_enhanced --plan ofat --knob aa_type=<value a>,<value b> \
     --warmup 30 --seconds 90 --minutes-per-run <measured> --budget-min 240
   ```

6. Story Mode only, never GTA Online. At the first sign of a kick press Ctrl+C, quit the game and
   run `vi_tune recover` (section 2.10).
7. Record the outcome as M9 in `STATE.md` (section 4), including every step that did not work. The
   campaign script never runs M9; it only lists these steps as manual.

## 2. Day 1 checklist

Plan for an attended session of several hours. Learn mode needs one game launch per setting, and a
sweep needs one launch per run (21 runs for two settings, see 2.7). You stay at the laptop the whole
time: `vi_tune` asks you to start the game and to quit it for every run.

### 2.1 Install and prepare

1. Buy and install the official PC version from an official store or the publisher's launcher.
2. Launch it once, finish the first-run prompts, enter single-player, choose the graphics settings
   you would play with, and quit. Two reasons: the value currently in the settings file is the
   baseline of each knob in a sweep, and files the game creates on its first launch would otherwise
   show up in learn-mode diffs.
3. **Decision:** choose a repeatable route, a stretch of single-player play you can repeat closely
   every time (same place, same path, same activity). A run measures `--seconds` (default 90) after
   a warm-up of `--warmup` seconds (default 15), so the route must last longer than both together.
   The 1 % low needs at least 1,901 app frame times, the intervals between 1,902 frames
   (`tail_frames` gate: the slowest ⌈1 % of n⌉ must be at least 20), so a game running below about
   21 fps needs a longer window: `--seconds` ≥ 1902 ÷ expected fps.
4. Keep a note of each setting you want to test: its menu label and the menu values you will
   compare. Learn mode records raw file values, and you will need this note to apply a result
   (2.9).

### 2.2 Check the machine with `vi_tune doctor`

```bash
vi_tune doctor --strict
```

`--strict` exits 1 when ETW capture is blocked; the last line must begin with
`capture readiness: etw ready`. Every `[BLOCK]` or `[warn ]` line prints its fix. Fix the ones in
the table below before measuring; `graphics_tools`, `refrender` and `isa_xml` concern only the
stand-in renderer and Track B. The quiet-machine protocol for measurement sessions (OA-6;
`RUNBOOK.md` §4) is: AC power, lid open, a fixed power mode that you record, `wsl --shutdown`, other
apps closed, no Defender scan running, about ten minutes idle. In `doctor` terms:

| Check | What to do |
|---|---|
| `capture_privilege` | Must be ok: OA-4 (section 1.1) |
| `elevation` | Run from an unelevated terminal; elevated, `vi_tune` refuses every launch except manual |
| `ac_power`, `power_mode` | Plug in AC. **Decision:** set the Windows power mode by hand and keep it for the whole sweep. `vi_tune --power-mode` exists, but its set path is unverified on this OS build (`docs/PHASE1_DESIGN.md` wave-1 notes) |
| `displays` | Disconnect extra displays, or set them to the primary's refresh rate |
| `wsl_vm`, `defender` | `wsl --shutdown`; wait for a Defender scan to finish |
| `onedrive` | Documents is under OneDrive: pause OneDrive sync while sweeping |
| `journal` | Pending entries from an earlier run: `vi_tune recover` (section 2.10) |
| `etw_sessions` | Close PresentMon and other frame-capture tools |

Keep the machine report next to the sweep's results. Choose the sweep folder now:

```bash
SWEEP="$LOCALAPPDATA/studious-palm-tree/tune/runs/gta6-first"
mkdir -p "$SWEEP" && vi_tune doctor --json > "$SWEEP/doctor.json"
```

### 2.3 Create `config/games/gta6.json` from the template

```bash
cp config/games/_template.json config/games/gta6.json
```

Then edit it. The rule (`config/games/_template.json` notes, `src/tune/include/vi/tune/manifest.h`):
ship a value only with a cited source; learn mode records everything else on your machine, in a
git-ignored overlay. Provenance values are `documented` (a cited public source; `source` is
required; never written), `unverified` (a lead, read-only), `in-tree` (defined by this repository,
used by the stand-in renderer) and `observed-on-this-machine` (recorded by learn mode). Only
`in-tree` and `observed-on-this-machine` knobs are ever written.

| Field | Day 1 |
|---|---|
| `id`, `display_name` | `"gta6"` (must match the file name), and a plain name such as `"Grand Theft Auto VI (PC)"` |
| `notes` | Replace the template's notes with sourced statements, as in `config/games/gtav_enhanced.json` |
| `d3d_api` | `"d3d12"` or `"d3d11"` only if the store page or publisher states it; otherwise `""` |
| `stores`, `install_discovery` | Store app id with `provenance: "documented"` and the store page URL as `source`; otherwise empty |
| `anti_cheat` | Keep the template (vendor `unknown`, `kernel: true`, `max_tier: "T2"`) unless a primary source names the vendor; then set `vendor`, `provenance: "documented"` and `source`. **Decision:** keep `kernel: true` unless a primary source says there is no kernel driver; it is the stricter policy |
| `process_match`, `launcher_images` | Leave empty: learn mode fills them |
| `settings_files`, `knobs` | Leave empty, or add a community lead as `unverified` with its `source` (read-only, never written), as `config/games/gtav_enhanced.json` does |
| `launch_modes` | Keep `manual` as the default. Rewrite its `note`: `vi_tune` shows it in every launch prompt, so a reminder such as "enter single-player and stand at the start of the route" helps. If the game has an online mode, add it with `kind: "forbidden_for_sweeps"` and a `reason`, as in `config/games/gtav_enhanced.json` |
| `benchmark` | Keep `kind: "none"`: a timed window while you play your route. **Decision:** if the game has a built-in benchmark, `kind: "menu_only"` makes `vi_tune` ask you to start it from the menu; warm-up plus window must then fit inside the benchmark's length (time it once first) |
| `capture` | Keep `{"preferred": "etw", "fallback": "none"}` |

A documented fact looks like this fragment (placeholders in angle brackets):

```json
"anti_cheat": {
  "vendor": "<vendor named by the source>",
  "kernel": true,
  "forbidden_in_game_dir": [],
  "max_tier": "T2",
  "provenance": "documented",
  "source": "<URL of the store or publisher page that states it>"
}
```

Check that `vi_tune` accepts the file. The loader is strict: an unknown key, a `documented` value
without `source`, a direct launch mode or `max_tier` above T2 with kernel anti-cheat, or more than
one default launch mode exits with code 4 and names the problem.

```bash
vi_tune games show gta6
vi_tune plan gta6 --dry-run
```

### 2.4 Learn mode

Learn mode is interactive and read-only: it never writes a game file. Its only output is the
proposed overlay `config/games/gta6.local.json`, written after you confirm it (git-ignored, because
a learned path outside Documents and LocalAppData can contain your user name). Close the game and
its launcher, then:

```bash
vi_tune learn gta6 --observe-seconds 180
```

`--observe-seconds` (1–600, default 30) is how long `vi_tune` watches for the game to appear; a big
game with a launcher needs more than 30 s. `--root DIR` (repeatable, `{KNOWNFOLDER:Documents}/...`
allowed) gives the settings folder up front; without it `vi_tune` asks. `--skip-process` and
`--skip-settings` repeat only one half.

| You do | `vi_tune` does and records |
|---|---|
| Answer `y`, start the game from its launcher, and keep its window in front until the time is up | Lists new processes (Toolhelp, no handles), samples the foreground window, and with OA-4 runs an ETW capture to see which process presents frames |
| Type the number of the game's process | Proposes `process_match.image_names` (that image) and `launcher_images` (its parent chain, minus shell processes), with the file version |
| Give the settings folder. **Decision:** where it is; for GTA V it is under `Documents\Rockstar Games` (community source); for GTA VI it is unknown until you see it | Snapshots the folder: up to 4,000 files, 4 levels deep, a SHA-256 per file, the text of small `.xml`, `.json`, `.cfg` and `.ini` files |
| Start the game, change exactly **one** setting in its menu, apply it, quit the game completely, answer `y` | Diffs the snapshot and prints each changed file; for XML the element, occurrence and old → new value, for JSON the pointer |
| Type a knob name (`a-z`, `0-9`, `_`). A file that already has a role (in the manifest or from an earlier step) keeps it and `vi_tune` does not ask. For a new file press Enter for `primary`, or, when `primary` already names another file, type a new role name, for example `second` | Proposes the settings file (path as `{KNOWNFOLDER:Documents}/...` or `{KNOWNFOLDER:LocalAppData}/...` when it lies there) under that role, and the knob: its locator and exactly two values, old and new. A role that already names another file is refused and asked again; while `primary` names another file, an empty answer skips the step, and end of input always does |
| Answer `y` to learn another setting, or `n` | Takes a fresh snapshot for the next step |
| Read the proposal, answer `y` | Writes `config/games/gta6.local.json` with provenance `observed-on-this-machine` |

Review the proposal before you confirm, in particular `launcher_images`. `vi_tune` refuses to write
settings while the game **or any listed launcher** runs (exit 3), so with a store client in that
list you must quit the store client before every run. **Decision:** keep it (safer: a launcher may
sync or rewrite settings, unverified for any specific launcher) or remove it from the overlay
afterwards (the post-run drift check still catches a rewritten file).

Limits of learn mode in this version:

- Only XML and JSON settings files can be learned (the format is read from the content, not the
  extension). A binary or INI-style file shows up in the diff as `(binary)`, never becomes a knob
  and is not added to the manifest; if the game keeps all its settings that way, the only sweepable
  knob is `proc.cpu_sets` (2.7).
- A knob has exactly the two values of its learn step. Learning the same name again replaces the
  pair.
- Each role names one settings file, and a file is recognised by its path (compared without
  regard to case, after the manifest's templates are expanded). The same file reached through
  another path, such as a junction or a symbolic link, counts as a new file and needs a new role.
- A step is refused when more than one value changed. If the game rewrites other values whenever
  it quits, see section 5.

Check the result: the knobs must now show `[observed-on-this-machine, writable]`.

```bash
vi_tune games show gta6
```

Then start the game once more, set every setting you changed back to the value you play with, and
quit. Each learn step left the last value you chose in the file, and a sweep's baseline is whatever
the file holds when the sweep starts.

### 2.5 Plan with a dry run

`plan` applies nothing. It prints the exact byte diff of every settings file, the launch mode,
which capture is available, and, with `--knob`, the sweep plan with its run count, time estimate
and statistical power. `plan` is always a dry run: `--dry-run` is accepted and changes nothing.

```bash
vi_tune plan gta6 --set <knob>=<value> --dry-run
vi_tune plan gta6 --plan ofat --knob <knob_a>=<v1>,<v2> --knob <knob_b>=<v1>,<v2> \
  --warmup 30 --seconds 90 --minutes-per-run <measured> --budget-min 240 --dry-run
```

Check that the diff touches only the value you expect, that `launch: manual (manual)` is printed,
and that the `capture auto:` line says `etw available`.

### 2.6 Smoke test: one run

Before a long sweep, rehearse the hand-offs once. `run` without `--set` changes no setting; it
snapshots the settings files and restores them if the game changed them.

```bash
vi_tune run gta6 --warmup 30 --seconds 90
```

What happens in every run, here and in a sweep:

1. `vi_tune` writes the run's settings (the game and listed launchers must be closed), starts
   telemetry, runs a fixed CPU calibration kernel (a thermal reference), then prints the launch
   prompt.
2. Start the game from its launcher, load into single-player and go to the start of your route.
3. Switch to the `vi_tune` console, type `y` and Enter, switch back to the game, and start the
   route. Only the window after the warm-up counts towards the foreground rule (the game must own
   the foreground in at least 99 % of samples), so the warm-up is your time to switch back.
4. Play the route without touching anything else until `vi_tune` asks the game to close. If it has
   not closed after 30 s, the console says "Please quit ... now": quit from the game's menu.
5. Quit the launcher too if it is in `launcher_images`. `vi_tune` checks the files, restores
   everything, waits for package power to settle (at most `--cooldown`, default 120 s) and starts
   the next run.

The run prints `run VALID` or `run INVALID` with the failed gates, and exits 8 when invalid.
Measure its wall-clock time, launch and loading included: that is your `--minutes-per-run`.
`vi_tune`'s own estimate (warm-up + window + 20 s + cooldown cap) cannot know your loading time.

### 2.7 The first sweep

```bash
vi_tune sweep gta6 --plan ofat --knob <knob_a>=<v1>,<v2> --knob <knob_b>=<v1>,<v2> \
  --objective smoothness --warmup 30 --seconds 90 --minutes-per-run <measured> --budget-min 240 \
  --out "$SWEEP"
```

- **Objective (Decision).** `smoothness` (default) maximizes the 1 % low of the game's own frame
  cadence (the ranking in `report.json` breaks ties by the lower display hitch rate). `latency`
  minimizes DisplayLatency p99, `efficiency` maximizes frames per second per package watt (for
  example for battery play), and `cadence_lock` scores how evenly frames land on every second
  refresh of the 60 Hz panel, for a 30 fps cap (`docs/ARCHITECTURE.md` Decision E).
- **Blocks.** A block runs every configuration once, in random order; the statistics compare
  candidate and baseline within each block. Leave `--reps` out and `vi_tune` picks the smallest
  number of blocks with which the Holm-corrected test can reach α = 0.05. With fewer, it prints
  `INSUFFICIENT POWER` and marks the report.

  | Candidates (configurations other than the baseline) | Blocks | Runs with `ofat` |
  |---|---|---|
  | 1 | 6 | 12 |
  | 2–3 | 7 | 21–28 |
  | 4–6 | 8 | 40–56 |

  `ofat` makes one candidate for every listed value that differs from the knob's current value.
  With two-valued learned knobs and each file value set back to one of the two (2.4), every knob is
  one candidate. For a first sweep, two or three knobs are enough. For more, `--plan halving`
  screens every candidate once and keeps the best third for the paired blocks.
- **Budget.** The plan is refused when runs × minutes per run exceeds `--budget-min` (default 120).
  `vi_tune` then suggests halving, fewer values or a larger budget.
- **CPU sets (optional axis).** `--proc cpu_sets=unset --knob proc.cpu_sets=unset,p` compares no
  process default CPU set (the OS decides) with a process default of the four P-cores. Whether that
  default also moves threads the game created before it was set is open campaign question M7.
  Other process settings (`priority`, `qos`, `timer_resolution`, `memory_priority`) need a right
  the anti-cheat cap (T2) does not grant, and every run that requests one fails the
  `knobs_achieved` gate.
- **Frame generation or latency settings.** A sweep over a knob named `frame_gen`, or whose name
  contains `latency` or `xell`, gets a DisplayLatency p99 limit with the smoothness objective:
  4 refresh periods by default, 66.7 ms on the 60 Hz panel. Pass `--latency-limit-ms X` to set
  the limit yourself whatever the knob names. `vi_tune` treats every `frame_gen` value except the
  text `off` as frame generation on, so with raw values such as `0` and `1` the runs with frame
  generation off are tagged `fg_unverified` too (a tag, not a failure).
- **During the sweep** you do not need to know which configuration a run uses. Do not open the
  graphics menu: a change there is undone at the end of the run, and a written file that changed
  makes the run invalid (`settings_drift`).
- **Stopping.** Ctrl+C finishes the current run, restores everything and leaves the sweep
  resumable. A run that stops hard (exit 3, the game not found within 120 s, a launch you cancel)
  stops the sweep the same way. Continue later, also on another day, with the same driver,
  displays and HAGS setting: `--resume` refuses (exit 2) when the driver, HAGS or the primary
  display's refresh rate has changed since the sweep started (1.2):

  ```bash
  vi_tune sweep gta6 --resume "$SWEEP"
  ```

### 2.8 Report

The sweep writes `report.md`, `report.json` and `results.csv` into the sweep folder and prints the
best configuration. To regenerate them (deterministically) from the sweep journal:

```bash
vi_tune report "$SWEEP"
```

Each run also has its own folder `run_NNN/` with `frames.csv`, `telemetry.jsonl`, `env.json`,
`knobs.json`, `settings_hashes.json` and `summary.json`. Section 3 explains how to read the report.

### 2.9 Apply the result

This version has **no apply command**: `run` and `sweep` restore every setting after each run, and
the library's optimizer result is not exposed by the CLI. To keep a result:

1. In `report.md`, the first bullet under the title names the best configuration (`cNN`) and
   why; the "Configurations" table gives its changes as raw file values.
2. Translate each raw value back to the menu label with your note from 2.1, and set it in the
   game's own menu. The game then writes its own file.
3. If the best configuration is the baseline ("no candidate is significantly better than the
   baseline"), keep your current settings.
4. A CPU-set result (`proc.cpu_sets`) cannot be applied outside a measured run in this version.

### 2.10 Recover when something goes wrong

Every change is written to the undo journal before it is made, and every settings file is backed up
first. The data folder is `%LOCALAPPDATA%\studious-palm-tree` (or `%VI_DATA_DIR%` when set): the
journal is `journal\journal.jsonl`, the backups `tune\backups\<sha256>.bak`. A restore writes the
backup back whatever the game wrote in the meantime.

- **Ctrl+C** restores everything itself. Closing the console, a crash or a power cut cannot be
  caught: the next `run` or `sweep` then refuses with exit 6 until you recover.
- Quit the game and its launchers, look first, then restore:

  ```bash
  vi_tune recover --dry-run
  vi_tune recover
  ```

- An entry that can never be restored (for example, its backup file is missing or no longer
  matches the journaled SHA-256) can be given up for good after review with
  `vi_tune recover --discard <id>`, then typing `discard <id>` when asked. The acknowledgement is
  journaled; you then fix that state by hand.
- **Decision:** if the game's settings still look wrong, use the game's own reset option or restore
  the file from its backup by hand.

## 3. Interpreting results

`report.md` has these parts:

- **First lines:** objective, best configuration and the reason, runs measured and valid, plan,
  number of blocks and the random seed. An `INSUFFICIENT POWER` banner or a `NOTE` line means no
  comparison could reach α = 0.05: treat every verdict as indicative only.
- **Configurations:** each configuration's changes, runs, valid runs and median objective.
- **Paired comparisons vs the baseline:** one row per candidate:
  - *pairs*: blocks in which both the candidate and the baseline produced a valid run. Every
    invalid run removes one pair and weakens the test.
  - *sign-flip p* and *Holm p*: the exact paired test, and its p-value corrected for the number of
    candidates (Holm).
  - *HL shift*: the Hodges–Lehmann estimate of the typical difference, candidate minus baseline,
    in the objective's unit and oriented so that positive means better. For `smoothness` it is in
    frames per second of the 1 % low: +1.5 would mean the candidate's 1 % low is about 1.5 fps
    higher. For `latency` and `cadence_lock` the sign is flipped, so positive still means better.
  - *interval (confidence)*: the range of shifts consistent with the data, at the confidence the
    number of pairs allows. The level is printed because only a few levels are achievable: 93.75 %
    with 6 pairs (`src/tune/include/vi/tune/stats.h`); the same formula gives 92.19 % with 7 and
    94.53 % with 8. An interval that contains 0 cannot tell the direction.
  - *verdict*: `better` or `worse` only when the Holm-corrected p is at most 0.05;
    `indistinguishable` otherwise; `insufficient` with fewer than 2 pairs. Indistinguishable is not
    "equal": this sweep could not tell the two apart.
- **Best configuration:** the `better` candidate with the largest shift that also meets the latency
  limit when one applies; otherwise the baseline. Statistical significance is not size: a `better`
  verdict with a shift of a fraction of a frame per second is real but may not be noticeable.
- **Runs:** every run with its gate failures. Invalid runs are excluded from the statistics.
- **Drift:** Spearman's rho of the residuals and of the calibration kernel against run order.
  `FLAGGED` (|rho| > 0.5) means performance trended during the sweep, for example as the chassis
  heated up or background load changed; treat the result with caution and consider repeating it.

Noise floor. For the stand-in renderer, a sweep starts with a null-workload run that sets a noise
floor and enables the `noisy` tag. A game has no null workload, so `noise_floor` in `report.json`
is `null` for GTA VI and no run is ever tagged `noisy`. The machine's own noise floor is
measurement M4 of the campaign on the stand-in renderer (`docs/measurements/`); within a game
sweep, the spread of the baseline's runs in the "Runs" table shows how repeatable your route is.

Tags in `results.csv` never invalidate a run but qualify it: `wsl_vm_running`, `defender_active`,
`noisy`, and `fg_unverified` (frame generation requested but no Intel frame-generation frames seen
in the capture).

Not quiet. `vi_tune` does not check the quiet-machine protocol (2.2) as a whole; `doctor` and the
`wsl_vm_running` and `defender_active` tags cover parts of it, and it prints no quiet label. You
decide the label: a sweep taken without the protocol is *not quiet* and is never presented as a
result (`STATE.md`, `RUNBOOK.md` §4). It may still be noted in `STATE.md` as an observation under
that label (section 4).

## 4. What to commit back

Every commit must be publishable (`CLAUDE.md`). Commit:

- `config/games/gta6.json` with documented facts and their sources, and leads marked `unverified`
  with theirs. No observed values: they stay in your git-ignored `gta6.local.json`, and anyone else
  runs learn mode on their own machine. No absolute paths, no user names.
- The sources you cited, added to `docs/KNOWLEDGE_INDEX.md`.
- A dated entry in `STATE.md`: the sweep's real output pasted (the first lines of `report.md` and
  its comparison table), the quiet or not-quiet label, the driver and OS build from the report's
  "Reproducibility" section, and every step that did not work.
- Measurement records under `docs/measurements/` only in the form `docs/measurements/README.md`
  defines. Today that file defines only the campaign's own output (written by
  `tools/campaign/run_campaign.py --publish`, nothing typed by hand, QUIET runs only), so a game
  sweep's files stay in the sweep folder until that README adds a format for them. Whatever you
  commit, read it first for personal data (paths, user names, device names).

Never commit: game files, settings files or their backups, saves, screenshots or video of the game,
executables, logos, `config/games/*.local.json`, or the `run_NNN/` folders. Push only when the
owner asks.

## 5. Troubleshooting

Exit codes (`tools/vi_tune/cli.h`): 0 ok, 1 other failure, 2 usage, 3 game running, 4 manifest
invalid, 5 capture unavailable, 6 pending journal, 7 elevated launch refused, 8 all runs invalid.

| Symptom | Cause | Fix |
|---|---|---|
| Exit 2 `process_match of 'gta6' is unknown` | Learn mode has not recorded the process | Section 2.4 |
| Exit 2 `knob '...' is read-only` | The knob is `documented` or `unverified` | Learn it (2.4); only observed knobs are written |
| Exit 2 `... is measured over time: use --seconds` | `--frames` on a timed title | Use `--seconds` |
| Exit 2 `the plan needs N min, over the M min budget` | Too many runs for `--budget-min` | Raise the budget, use `--plan halving`, or test fewer values |
| Exit 2 `cannot resume: ... changed since sweep start` | The driver, HAGS or the refresh rate changed while the sweep was stopped | Start a new sweep with a new `--out` (1.2) |
| Exit 3 `the game or its launcher is running` | Game or a `launcher_images` program is open while `vi_tune` writes settings | Quit both, then resume (2.4 on launchers) |
| Exit 4 at load | Manifest or overlay invalid (unknown key, missing `source`, ...) | The message names the field; fix it |
| Exit 5 | No usable capture: ETW needs OA-4 | Section 1.1; `vi_tune doctor` |
| Exit 6 | Pending undo-journal entries | Section 2.10 |
| Exit 7 | Terminal is elevated | Use an unelevated terminal |
| Exit 1 `manual launch cancelled` or `the game process did not appear` | Prompt not confirmed, or the game took more than 120 s to start after `y` | Confirm only when the game is loaded; resume |
| Learn: `0 file(s) snapshotted` | Wrong folder | Give the right folder; templates such as `{KNOWNFOLDER:Documents}/...` work |
| Learn: `the snapshot was truncated` | Folder holds more than 4,000 files | Point at a narrower folder |
| Learn: `no new process came to the foreground` | The game started too late or stayed behind other windows | Raise `--observe-seconds`; keep the game in front |
| Learn: `N attribute values changed: change exactly ONE setting` | You changed two things, one menu option changes several values, or the game rewrites other values when it quits | Repeat the step. If it happens every time, this version cannot learn that setting: skip it. If the game changes the file on every quit, a sweep that writes the file would also fail `settings_drift` on every run |
| Learn: the file is listed as `(binary)` and `no single settings change to learn from in this step` follows | The format is not XML or JSON | Only `proc.cpu_sets` can be swept (2.7) |
| Gate `foreground` | Another window took the foreground during the window | Leave the game in front until it is asked to close |
| Gate `tail_frames` | Fewer than 1,901 app frames in the window | Raise `--seconds` (2.1) |
| Gate `settings_drift` | The game changed a file `vi_tune` wrote (any byte), for example clamping a value it does not accept on this GPU | Drop that value from the sweep. If every run fails it, the game rewrites the file on each quit and this version cannot sweep knobs in that file |
| Gate `knobs_achieved` | A process setting above the T2 cap was requested | Use only `cpu_sets` for anti-cheat titles; `plan` does not warn about this |
| Gate `environment` | Driver, HAGS or refresh rate changed since this `vi_tune sweep` invocation started | Do not update drivers or change displays mid-sweep (1.2); start a new sweep |
| Gate `power_events` | AC unplugged or power mode changed during the window | Stay on AC; do not touch the power mode |
| Gate `capture` | ETW events or buffers lost | Close other capture tools (`doctor` `etw_sessions`); reduce background load |
| Gate `process_exit` | The game crashed or closed before the window ended | Check the route length against `--warmup` + `--seconds` |
| Gate `telemetry` | A telemetry source did not cover the window | Repeat the run; if it persists, check `build/release/bin/vi_telemetry_probe.exe --list-sources --env` |
| Anti-cheat warning or kick | Unknown reaction to measurement | Ctrl+C, quit, `vi_tune recover`; record it; do not continue |
