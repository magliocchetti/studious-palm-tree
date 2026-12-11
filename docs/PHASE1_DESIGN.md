# PHASE 1 DESIGN — `vi_tune` (Track A) + console-translation playground (Track B)

> **Status (final, 2026-12-11):** historical design record of studious-palm-tree's Phase 1, produced 2026-12-09 by workflow run `wf_eff1ac98-39a` (6 sourced research topics → design draft → independent adversarial critique → revised design). Implemented wave by wave on the owner's **CONTINUE**; waves 3 and 4 were integrated and committed together. **Waves 0–4: DONE** (2026-12-09 to 2026-12-11); the integration notes below record where the implementation departs from the component specs and override them, and the specs themselves are kept as designed. Wave 5 (`campaign`) ships as a one-command script the owner runs on a quiet machine (`tools/campaign/run_campaign.py`; procedure in `RUNBOOK.md`, wave-5 notes below); its output format is in `docs/measurements/README.md`. The project is now parked until GTA VI's official PC release: current status and evidence in `STATE.md`, release-day steps in `docs/GTA6_PC_RELEASE_PLAYBOOK.md`.

> **Editor's note on the owner's message.** The owner's "THE DESIGN IS OK, THE IMPLEMENTATION WAVES NO" meant *finish the design, do not start implementing yet*. The revising agent read it as *rework the wave plan*. The reworked plan is kept because it fixes real build-order defects the critic found (see §1), and its gate OA-0 already requires the owner's CONTINUE before wave 0.

> **Editor's correction (OA-9).** OA-9 calls the GTA V PC research topic "pending"; it actually
> completed in this same run (28 sourced findings — digest section "GTA V PC (Enhanced 2025 +
> Legacy)…"). OA-9 is therefore satisfied, and the critique appendix's remark that the topic "never
> ran" is stale for the same reason. The design's rule still holds: GTA V manifests ship only
> sourced values (marked with provenance) and everything else is filled by learn mode on this machine.

> **Editor's note on names and references (2026-12-11).** This design was written while the
> project's working title was VI-NATIVE; the project is now studious-palm-tree. Commit `3040149`
> renamed the code side: `VI_NATIVE_DATA_DIR` became `VI_DATA_DIR`, and the per-user data directory
> `LocalAppData/VI-Native` became `%LOCALAPPDATA%\studious-palm-tree`; the `vi_` prefix and
> `vi_tune` keep their names. `docs/RUNBOOK.md` (§1, fix 7) is `RUNBOOK.md` at the repository root.
> "STATE open issue 1 / 2 / 5" refers to the list in `STATE.md` as of 2026-12-09: 1 = the corrupt
> MSVC header and Visual Studio repair (OA-10; the owner replaced the header on 2026-12-10 and the
> overlay is retired), 2 = Graphics Tools (installed 2026-12-10, OA-5), 5 = the P-core vs LP-E FMA
> anomaly (still open; campaign M1). `STATE.md` now lists open issues by topic, not by number.
> The integration notes are dated. The wave-1 and wave-2 notes were written before the owner granted
> OA-4 (Performance Log Users) and OA-5 (Graphics Tools) on 2026-12-10, so their "unexecuted until
> OA-4" and "waits for OA-4" remarks and the wave-2 probe's "Graphics Tools absent; capture
> privilege: none" are superseded: the live ETW tests, `tune_e2e_etw` and `test_refrender_gbv`
> (headless path only, both barrier models) ran in the wave-3/4 integration (`STATE.md`).

Research digest: `docs/research/PHASE1_RESEARCH_DIGEST.md`. Machine-readable design + critique: `docs/research/2026-12-09_phase1_design.json`. Scope rules: `docs/SCOPE_AND_LEGAL.md`.

## Wave-0 integration notes — what later waves must know (2026-12-09)

These override the component specs below where they conflict (the JSON is left as generated).

**Owner gates answered:** OA-0 (CONTINUE), OA-1 (delete the 2 PresentMon `Tools/*.exe`), OA-2
(**pin PresentMon v2.6.1**, tag commit `95d0312a`), OA-3 (TOFU fetch of the AMD ISA XML — done,
licence MIT / "AMD Public Use"). OA-8: WSL has clang-18/llvm-objdump-18/llvm-readobj-18 but **no
ld.lld-18**, so the gfx1030 corpus is ET_REL objects.

**`capture` / `telemetry` / `refrender` (PresentMon is v2.6.1, not dev 02aa0982 — full diff in
`security/DEPENDENCY_AUDIT.md` §5.2):**

- `PresentData/CMakeLists.txt` does not exist in v2.6.1: take the same 8 TUs from
  `PresentData/PresentData.vcxproj:372-379`. `Provider/CMakeLists.txt` is dev-only too.
- `mc/` has the **older API**: `UnifiedSwapChain::Enqueue(FrameData&&, MetricsVersion)` → `ReadyItem`
  and `ComputeMetricsForPresent(..., MetricsVersion)`; no `ProcessPresent`/`ReadyDisplayRow`,
  `AnimationErrorTracker`, `DisplayFrameQueue`, or SIMULATION_FPS metrics. Design text that names
  `ProcessPresent` must be read as the v2.6.1 equivalents.
- Gold-CSV flag derivation is at `Tests/PresentMon.cpp:247-279` in v2.6.1 (no `--track_pc_latency`
  for V2 CSVs); `mTrack*` flags at `PresentMonTraceConsumer.hpp:332-343`.
- `igcl_api.h` power/thermal-limit block is at `:6508-6522` in v2.6.1.
- PresentMon is promoted to `third_party/GameTechDev__PresentMon` (its `AGENTS.md` neutralized).

**`b2_decoder` (wave 2):** `GPUOpen-Tools__isa_spec_manager` was promoted on 2026-12-10, once the
owner closed it in VS Code (its Git integration had held a handle that blocked the rename).
The AMD XML is at `third_party/amd_isa_xml/` with per-member sha256 in `config/deps.lock.json`. In
the ET_REL corpus objects the raw `kernel_code_entry_byte_offset` in each `.kd` is 0; the real value
comes from the `.rela.rodata` relocation against the kernel symbol. Every corpus kernel has
`kernel_code_properties` 0x409, `.max_flat_workgroup_size` 256, wave32, IEEE mode, denormals kept,
round-to-nearest-even — exactly what the C++ references assume. tinyxml2 8.0.0 asserts
(CVE-2024-50614/50615) are live only in Debug builds of the test-only oracle.

**Shared-library behaviour later code relies on (`vi_core`):** `json::parse` clamps `max_depth` to
256; `json::Value` copies alias — call `clone()` before editing a copy; `UndoJournal::pending()`
returns deep copies and a failed `record()` consumes its id (ids may have gaps); in a 1-column CSV an
empty field is written as `""`. Measured `D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS` on the Arc 140V:
**49152 bytes** for CS/AS/MS (`summary.max_groupshared_cs_bytes`).

**Gates:** `tools/ci/check_must_run.py` + `config/must_run.json` (W0 = 35 Phase 0 tests + 6 core
tests + `test_gpu_corpus_refs`). Known limit: a test exe whose cases partly pass and partly
`VI_SKIP` exits 0, so partial skips are invisible to the gate (none occurred in wave 0).

**Citation fix:** the `b2_corpus` spec cites `research.json:530` / `DIGEST:251` for the `-nogpulib`
library-call claim; the claim is at `docs/research/2026-12-09_phase1_research.json:888` /
`PHASE1_RESEARCH_DIGEST.md:419` (the shim comment is already corrected).

## Wave-1 integration notes — what later waves must know (2026-12-10)

**`capture`** (PresentMon v2.6.1): replaying the 6 gold ETLs reproduces the console's default CSVs
(1,448 rows × 32 columns; an independent re-check found 0 of 46,336 cells off by more than 1e-4,
largest difference 9.1e-13). One capture per process (`ERROR_BUSY` otherwise); the stop-drain rule is
documented in `capture.h`. The stale-session sweep treats only `vi_*.exe` and `test_capture_*.exe`
as live owners: later in-process users (`hw_probe_p1`, refrender `--capture inproc`, tune tests)
must run as `vi_*.exe` or extend `vi::capture::is_capture_image_name`, otherwise a sweep stops their
live `VI-Capture-<pid>` session. Real-time paths (live session, drain on stop, `QueryEtwStatus`
health, `--pid/--process-name`) are unit-tested but **unexecuted until OA-4**. PresentMon bumps:
`src/capture/tools/pm_subset_lock.py --update`, review the lock diff, re-run `test_capture_gold_etl`.

**`telemetry`**: `summarize()` marks a window invalid when an available energy/busy source does not
cover `[qpc_begin, qpc_end]` or a counter decreases — `tune_core` must start the `Sampler` before
the benchmark window and stop it after. IGCL items are accepted only with the expected
`ctl_units_t`; a driver reporting other units yields NaN channels. Measured here (ControlLib
1.2.291.0, embedded Authenticode signature): 0 temperature sensors, 0 power domains; IGCL
`timeStamp` is uptime-like (~6.8e5 s) despite `igcl_api.h:6480` saying "since 1970"; HAGS supported
and enabled; **3 displays attached** (60 Hz primary + two at 100 Hz — which explains the 100 Hz DWM
timing seen in Phase 0); PDH "Processor Frequency" reads a constant 2200 MHz (use *Actual
Frequency*). The PDH CPU channels were swapped in the interrupted WIP; fixed and pinned by a
static_assert. Hardening item: the ControlLib Authenticode gate checks chain validity, not signer
identity.

**`procctl`**: callers pass `SnapshotOptions.detail_pids` (or `query_details=false`) — the default
opens a query handle on every process, anti-cheat services included. `apply()` makes exactly one
`OpenProcess` attempt and never escalates; restore writes only fields that differ from the journaled
"before" and skips exited/reused PIDs. `tune` recovery must call `register_process_state_restorer`
and `register_power_mode_restorer` before `restore_all()`. Measured: a grandchild inherits only
memory priority (not default CPU sets, priority class or QoS); Game Mode allocated no CPU sets. The
power-mode *set* path is opt-in (`VI_TEST_ALLOW_POWER_MODE=1`) and still unverified on build 26340.
Run the suite **unelevated**: procctl's child-spawning cases skip when elevated.

**`b1_patcher`** — spec deviations kept: EXTRQ/INSERTQ via PEXT/PDEP + LEA (flag-free) instead of
SHRX/SHLX with a PUSHFQ merge; the CPU-state harness carves 64 KiB from the thread stack (exception
dispatch checks stack limits); MOVNTSD/MOVNTSS added as an inline rewrite; the planner refuses a
replacement whose own instructions the host lacks (BMI2, SSE4.1, …). `mini_json` is retired;
`vi::json::parse` is stricter (duplicate keys and loose numbers rejected, UTF-8 BOM accepted). **For
`b1_bridge` (wave 3):** (1) restore the guest MXCSR when unwinding through an RCP/RSQRT trampoline
whose memory operand faults; (2) SEH `__except` and C++ catch continuation targets are unknown to the
CFG (handler data in `.xdata` is not parsed) and can fall inside a trampoline span — parse them before
patching MSVC guests that use EH; (3) *(unverified)* under a hypervisor the patched CPUID answers the
0x40000000+ leaves with zeros. Phase 0's "455 ntdll functions lifted" figure is OS-build dependent:
on the current build, lifting all ntdll exports gives 266 of 2,430 roots, byte-identical between the
wave-0 and wave-1 `vi_recomp`.

**Gate:** W1 adds `test_capture_frames` (an extra capture correctness test) to `config/must_run.json`.
Wave-1 closing gate: `check_must_run --wave W1 --cumulative --gate OA-1` (OA-4-gated
`test_capture_live` is not required yet).

## Wave-2 integration notes — what later waves must know (2026-12-10)

**`refrender_core` → `refrender_features` (wave 3), seam changes made in review:**
`ILatencyHook::init(RenderServices&)` no longer takes a swap chain and runs *before* the swap chain
is created; XeFG reaches XeLL through `ILatencyHook::native_handle()` / `RenderServices::latency_hook()`
(call `xefgSwapChainSetLatencyReduction` inside `create_swap_chain`). `IUpscaler::input_extent()`
gets device access (for `xessGetOptimalInputResolution`). `PresentFrame` carries the HUD-less colour
in the back-buffer format plus view/projection matrices stored `m[row][col]` for column vectors —
XeFG expects the DirectXMath row-vector convention, so transpose. Registration: upscaler `xess_sr`;
present path `xefg` requiring `xell=on` (exit 4 otherwise); latency hook `xell`; streamer `dstorage`;
each with a DLL-presence probe (unavailable → exit 5, listed in the schema). Data conventions: colour
`R16G16B16A16_FLOAT` (alpha 0 = background); depth `R32_TYPELESS`, 0 near / 1 far; motion
`R16G16_FLOAT` = previous UV − current UV, unjittered, at the internal extent; jitter Halton(2,3),
index `frame % 32 + 1`, in (−0.5, 0.5) internal pixels. The core overwrites the HUD-less/depth/motion
textures every frame, so XeFG tags them `XEFG_SWAPCHAIN_RV_ONLY_NOW`. Reference headless hash (64
frames, 320×200, 8 warm-up, default settings): `c5ae8bfd…72bd`, identical across processes, barrier
models and `pso_cache=cold`. Barrier correctness stays **unverified until OA-5** (the GBV test covers
the headless path only). The wave demo `refrender --bench-frames 600` opens a borderless,
monitor-sized window, so it runs in the quiet measurement session, not while the owner works.

**`tune_core` → `tune_cli` (wave 3):** call `vi::tune::register_restorers(journal, fs)` before
`restore_all()`; call `load_knobs_from()` on the refrender manifest; set `SweepSpec::latency_limit_ms`
whenever frame-generation or frame-latency knobs vary (the design gives no default — `tune_cli`
supplies one); wire `SetConsoleCtrlHandler` to `SweepRunner::stop_requested`; validate `--reps`
against `vi::tune::kMaxReps` (24); the executable must be named `vi_tune.exe` so capture's
stale-session rule treats its session as live. `recover` needs a reviewed *discard/acknowledge* path
for journal entries that can never be restored (e.g. the game rewrote the file after a crash).
**Statistical power:** with 6 paired blocks the smallest sign-flip p is 1/32, so Holm across two or
more candidates can never reach α = 0.05 — use ≥ 7 blocks for 2–3 candidates and ≥ 8 for up to 6
(`report.json` has a `power` block). Hodges–Lehmann interval: the default policy takes the largest
achievable confidence ≤ 95 % (for n = 6: [W(2), W(20)] at 93.75 %); the design's [min, max] at
96.9 % is also implemented and `report.json` records `ci_policy`. The real backends (ETW capture,
Sampler, launch, exit watcher, shaper, power guard) compile but have not run end to end; the ETW
path waits for OA-4. `config/games/gtav_enhanced.json` ships a PCGamingWiki-sourced settings path and
three locators, all marked unverified and read-only (0 writable knobs) until learn mode confirms
them. Golden files: re-run the golden tests with `VI_TUNE_UPDATE_GOLDEN=1` and review the diff.

**`hw_probe_p1`:** `hw_probe --only <section>` now *merges* into an existing `--out` profile
(recording `partial_updates.<section>`) — always pass `--out` outside wave 5. A python test asserts
that `docs/HARDWARE_PROFILE.md` is the rendering of `config/hardware_profile.json`, so the campaign
regenerates both together. Measured by execution (not a quiet machine; facts, no timings): without
an attribute the driver used wave32 for 64-thread groups and `[WaveSize(32)]` is accepted and
honoured; `cs_6_10` `[GroupSharedLimit]` round-trips at 40,960 and 49,152 bytes while 65,536 is
rejected at PSO creation (`E_INVALIDARG`, device limit 49,152); `-denorm preserve` keeps all 7 f32
denormal cases and `-denorm ftz` flushes all 7; Graphics Tools absent; capture privilege: none.

**`b2_decoder` → `b2_ir`/`b2_backend`:** all 1,453 corpus instructions decode exactly as
llvm-objdump-18 prints them, and 4,338 table rows agree with `isa_spec_manager`. API in
`vi/gpu_xlat/decoder.h`: `decode_one`, `decode_stream`, `format`, `field_value`, `branch_target`;
`Operand.implicit` marks M0/EXEC/memory pseudo-operands, `Operand.encoded=false` the implicit VOP2
carry/VOPC vcc; `Instruction.op_id` is stable only within one table build; lane masks are one dword
in wave32. Text formatting outside the corpus (DPP, MIMG, MUBUF/MTBUF, EXP, VINTRP, VOP3P modifiers,
VOP3 op_sel, symbolic hwreg/sendmsg) is not yet checked against LLVM. `code_object::parse` bounds
copied bytes (4× image + 64 KiB) and MessagePack values; stripped ET_DYN objects with only `.dynsym`
kernel descriptors are rejected by design. Configure requires an XML declaring
`<ArchitectureName>AMD RDNA 2</ArchitectureName>`, otherwise the decoder tests exit 77.

## Wave-3/4 integration notes — what the campaign and release day must know (2026-12-11)

**Live capture loses the tail unless it is drained (root cause, PresentMon v2.6.1
`PresentData/PresentMonTraceConsumer.cpp`).** A completed present is dequeued only when none of
`WaitingForPresentStop`, `WaitingForFlipFrameType` or `WaitingForFrameId` is set (`UpdateReadyCount`
:2536-2558), and presents leave the ring strictly in completion order (`DequeuePresentEvents`
:3626-3640), so one held present holds back everything after it, from every process.
`WaitingForFlipFrameType` (set :2218-2221) is cleared only by the next MPO3 v8 flip event on the
same layer (:1417-1466): a DWM present on an unchanging monitor waits forever, and this machine has
three displays. `WaitingForFrameId` (set by `ApplyPresentFrameType` :3565-3577, i.e. whenever the
app emits Intel-PresentMon frame-type markers, as refrender does) is cleared only by a later present
of the same process (:2357-2408), so a process's last present waits forever. The only time-based
release is the stale-deferral rule (:2455-2467), and `ProcessStop` (:2861-2886) completes nothing.
Measured before the fix: 27 of 120 presents held at stop (`test_capture_live`), 13–64 measured
frames missing in the oracle and `tune_e2e_etw` runs. Fix: `PmSession::release_deferred_at_end()`
runs after `ProcessTrace` returns (real-time sessions only, so ETL replay still matches the
PresentMon console) and releases every *completed* held present with PresentData's own expiry rule;
incomplete presents are never invented. `Health::released_at_end` / `incomplete_at_end` report it
(informational, not part of `valid()`; also in the capture summary JSON). Seen: up to 40 released
in one run, 0 incomplete. A capture still never reports a swap chain's **first** present or its
**last displayed** present (metrics need the next one).

**Measurement window.** A measured window must end before an application's last frames.
`refrender --post-roll-frames P` (CLI default 4 for windowed fixed-work runs; `RunOptions` default
0) presents P extra frames with all markers but does not record them; teardown then waits up to
500 ms for `GetFrameStatistics().PresentCount` to reach `GetLastPresentCount()` (with `DwmFlush`),
reported as summary `present.final_present`. Game manifests gain `benchmark.window`:
`trailing_frames` (default; correct only if the title keeps presenting after the benchmark) or
`app_frame_id` (refrender): the orchestrator takes the ETW frames whose provider frame id is in
`[warmup, warmup+frames)` and never fills gaps — the `frames_missing` gate catches them. Frame 0 is
never captured, so `app_frame_id` runs need `--warmup >= 1` (preflight warns). Tests now assert
*no measured frame missing* (`aval::window_complete`), stricter than the old one-frame allowance.

**XeLL.** Headless runs send `PRESENT_START/END` where a windowed run presents; `frame_cap_hz` with
`xell=on` goes to `xellSetSleepMode` (`minimumIntervalUs = round(1e6/hz)`) and the core limiter is
off (`ILatencyHook::limits_frame_rate()`). libxell occasionally returns a report under the wrong
frame id (seen: frame 1's and frame 16's reports labelled id 0 — the cause of the 1-in-24 flake);
`vi/refrender/report_attribution.h` accepts only unique ids rising with time and counts conflicts
(`report_conflicts`). Not reproduced in 275 runs after the fix; an untested idea is that refrender's
first frame id 0 triggers it (the XeLL guide's example starts at 1).

**`b2_backend`: barriers, `-O3`, NaN bits, LDS.**
- D3D requires a `GROUP_SYNC` barrier in group-uniform control flow (DirectX-Specs
  `d3d/WorkGraphs.md`:4433; `AllMemoryBarrierWithGroupSync` = `Barrier(ALL_MEMORY,
  DEVICE_SCOPE|GROUP_SYNC)` :4499-4501). The emitter now leaves the wave-uniform dispatcher at every
  `s_barrier` and runs one outer scheduling loop, executed by every thread of the group, that holds
  the only group sync; three rotating groupshared slots carry the group-wide decisions. Ended waves
  keep participating; a non-terminating wave gets a `StepLimit` fault instead of hanging the GPU.
- **Intel driver-compiler miscompile (UMD 32.0.101.8860):** two loop-carried variables that receive
  the same SSA value (k07: `v55 = v49`) were mis-coalesced at `-O1..-O3`, and also at `-Od` under
  GPU-based validation; the `-O3` DXIL is correct. Workaround: every write to a loop-carried variable
  is XORed with `vi_zero & (0x80000000 | n)` (root constant `kZero`, always 0). DXC now runs at
  `-O3`. Re-test after a driver update: `vi_gpu_xlat translate tests/gpu_corpus/out/k07_nested_loop_divergent.o
  --kernel k07_nested_loop_divergent --out k07.hlsl --run --seed 1 --no-salt --dxc-opt -O3` (today:
  "GPU DIFFERS FROM the interpreter"). Candidate bug report to Intel; not reduced to a minimal shader.
- D3D leaves NaN bit patterns open, so B2 fixes a rule for FAdd/FSub/FMul/Fma/FFloor (f32) and f16
  FMul: the first NaN operand, quieted; otherwise the default NaN `0xFFC00000` / `0xFE00` (RDNA2 ISA
  guide §3.5 p.15, §12.8, V_LOG_F32 p.140, V_SQRT_F16 p.146). Which NaN wins when several are NaN is
  B2's choice, not verified on RDNA2 hardware. Interpreter and emitted HLSL share it (`fp16.h`).
- D3D has no wave memory scope (`WorkGraphs.md`:4417, :4429-4431), so the emitter inserts an LDS
  sync point (a group sync) wherever a wave could read LDS after an LDS store, or store after an LDS
  access, with no `s_barrier` between. **Not handled:** the same intra-wave ordering for global (UAV)
  memory, and inter-wave spin-waits without `s_barrier` (they end in `StepLimit`). Groupshared
  overhead is now 16 bytes (`hlsl::kGroupSharedOverheadBytes`).

**Other limits recorded by the reviews.** `b1_bridge`: growable-function-table
`RUNTIME_FUNCTION_INDIRECT` entries for depth-0 trampolines are undocumented by Microsoft (verified
empirically only); CLZERO and VEX `VRCP/VRSQRT` ymm trampolines are never unwound in a test.
`b2_ir`: `S_BRANCH` has no semantics entry (the spec limits the table to corpus opcodes); denorm
modes 0–2 are untested. `tune_cli`: only Ctrl+C is shielded from a directly launched title —
Ctrl+Break or closing the console still reach it. The interpreter counts its step limit in IR
instructions (default 2^24) and the GPU in dispatcher cases (2^20).

## Wave-5 notes — the campaign script (2026-12-11)

Wave 5 is one stdlib-only command, `.venv/Scripts/python.exe -I tools/campaign/run_campaign.py`
(about 66 minutes estimated, including the 10-minute idle wait; `--quick` is a smoke test of about
5 minutes). It runs only the existing tools in `build/release/bin`, starts with a read-only
preflight that classifies the run as QUIET, NOT QUIET or SMOKE, and writes raw output to the
git-ignored `runs/campaign/<run id>/`. `--publish` copies the summary to `docs/measurements/` only
for a quiet, full, complete run on a clean tree with up-to-date binaries. Format, statistics and
known limits: `docs/measurements/README.md`. Departures from the spec above:

- The script never runs `wsl --shutdown` and never starts `wsl.exe` (M1 calls `host_inventory.py
  --no-wsl`); the quiet-machine protocol's WSL step is the owner's, and a running WSL 2 VM makes the
  run NOT QUIET.
- M2 compares `vi_tune run --capture inproc` with `--capture etw` (vi_tune's own ETW session)
  instead of a separate `vi_capture.exe`, and reports `vi_tune.exe`'s total CPU time: the LP-E share
  of capture CPU time is not measurable with the existing tools. M3 runs on an idle desktop.
- M5 cannot tell whether PresentFrameType or FlipFrameType carried `Intel_XEFG`, because the capture
  CSV merges the two.
- M6 calls a source "tracking the load" when its per-level median rises strictly with the shading
  level (Spearman ρ over replicated levels cannot reach 1).
- M7's Game Mode flags of a foreground app are `not_measurable`: the campaign never takes the focus.
  The power-mode question runs only with `--allow-power-mode` (OA-11), never elevated.
- Every campaign window is non-activating, so `vi_tune`'s foreground gate (`gates.h`) invalidates
  each run it launches; M10 adds a labelled re-analysis that waives only that gate. A manifest flag
  such as `benchmark.requires_foreground: false` would make unattended sweeps valid on their own
  (not implemented).
- M9 (GTA V Enhanced rehearsal) is never automated (OA-7); it is recorded as skipped with the manual
  steps (`docs/GTA6_PC_RELEASE_PLAYBOOK.md` §1.3).
- Tested so far: unit tests with injected runners for every mode, and `--quick` smoke runs on
  2026-12-11 with work apps open (NOT QUIET, nothing published). Full mode,
  `--allow-power-mode` and a real console Ctrl+C have not run on this machine.

## Contents

1. Summary, wave rules and corrections
2. Wave plan
3. Components (18)
4. Owner actions (gates)
5. Risks
6. Appendix — adversarial critique of the draft

## 1. Summary, wave rules and corrections

DESIGN ONLY. Nothing was implemented or executed in this run.

HOW THE OWNER'S MESSAGE WAS READ
"THE DESIGN IS OK, THE IMPLEMENTATION WAVES NO" is read as: keep the component designs and rebuild the wave plan.
- Every component design is kept. The critic's blocking issues are fixed inside them.
- The wave plan below replaces the old one.
- Wave 0 starts only after the owner reads this plan and replies CONTINUE (OA-0).

WHAT WAS WRONG WITH THE OLD WAVES, AND THE FIX FOR EACH
1. Wave 0 would not build. It deleted mini_json, but tests/unit/recompiler/test_cfg.cpp:12, test_compat.cpp:10 and test_lift_diff.cpp:18 still use it, and those files belonged to a wave 1 owner.
   - Fix: p1_scaffold now only adds the new vi::json::parse.
   - b1_patcher (wave 1) owns all of src/recompiler/** and tests/unit/recompiler/**, so it migrates those users and then deletes mini_json.
2. MASM was enabled in the wrong place. CMakeLists.txt:1 pins cmake_minimum_required(VERSION 3.28), so CMake policy CMP0220 (new in CMake 4.5) behaves the old way. Under that, a language must be enabled in the top directory shared by every target that uses it (.venv/.../cmake-4.5/Help/policy/CMP0220.rst). The harness assembly is also used by the bridge in src/isa_bridge and by tests.
   - Fix: p1_scaffold adds enable_language(ASM_MASM) to the root CMakeLists.txt in wave 0. ml64.exe is present in MSVC 14.51 bin/Hostx64/x64.
3. The renderer's feature files (XeSS-SR, XeLL, XeSS-FG, DirectStorage) could not compile without editing the core renderer's build file.
   - Fix: refrender_core sets up the XeSS, DirectStorage and DXC include paths and HAVE defines on the features library ahead of time.
4. tune_core depended on feature names defined in the same wave.
   - Fix: refrender publishes --dump-settings-schema, and the vi_tune refrender manifest reads it at runtime. The two are not coupled at build time.
5. The vi_tune command-line tool had no owner.
   - Fix: new component tune_cli, wave 3.
6. tools/CMakeLists.txt needed a later exception.
   - Fix: the hw_probe build lines move verbatim into tools/hw_probe/CMakeLists.txt in wave 0. tools/CMakeLists.txt is then frozen.
7. Documentation files had no owner.
   - Fix: the per-wave integration step owns STATE.md, docs/PHASE1_DESIGN.md, docs/RUNBOOK.md, docs/ARCHITECTURE.md and docs/KNOWLEDGE_INDEX.md.
8. Owner-approval gates were implicit, and tests could pass just by skipping.
   - Fix: each gate is named explicitly (OA-1 to OA-11).
   - tools/ci/check_must_run.py compares the ctest --output-junit report against the per-wave lists in config/must_run.json. A test that was skipped, not run, or is missing counts as a failure.
9. The end-to-end validation had no gate. It now waits explicitly on OA-4 (Performance Log Users) and does not quietly degrade to skips.

WAVE RULES
- R1. Shared build files are edited only in wave 0, by p1_scaffold: the root CMakeLists.txt, tests/CMakeLists.txt, tests/integration/CMakeLists.txt, tools/CMakeLists.txt, cmake/* and .gitignore.
- R2. Owned paths never overlap within a wave. Later components extend a directory only through globs set up by its first owner:
  - src/refrender/features/*.cpp (an OBJECT library)
  - src/gpu_xlat/*/*.cpp
  - tests/unit/{refrender,gpu_xlat}/test_*.cpp
  - tests/integration/*/
- R3. depends_on only ever points to an earlier wave.
- R4. Phase 0 code is changed only by:
  - p1_scaffold (wave 0, the files it lists)
  - b1_patcher (wave 1, src/recompiler)
  - hw_probe_p1 (wave 2, tools/hw_probe)
  - campaign (wave 5, regenerated hardware profile)
  The 35 Phase 0 ctest targets are the regression gate in every wave.
- R5. Docs, STATE.md and the commit belong to the integration step. Components hand over lists of sources to cite.
- R6. If an entry gate is not met, only the gated component and the components that depend on it move to the next wave; the rest go ahead. No wave closes unless check_must_run passes.
- R7. Each wave has at most 4 components and about 12.5k estimated lines, and ends with a demo command whose real output is pasted into the wave report.
- R8. Each wave runs: implement in parallel, adversarial review, integrate (devenv build release with 0 warnings, full ctest with JUnit, check_must_run, pytest), update STATE.md, commit, push, report, then STOP until the owner says CONTINUE.

WAVES (Track A sets the order: sensors, then stand-in plus orchestrator, then CLI, then validation, then campaign. Track B fills the parallel slots.)
- Wave 0, foundations: p1_scaffold, vendor_intake, b2_corpus.
  - Gates: OA-1, OA-2 and OA-3 apply only to vendor_intake sub-steps.
  - Demo: build + ctest + build_corpus.py --check.
- Wave 1, Track A sensors and actuators + B1 patcher: capture, telemetry, procctl, b1_patcher.
  - Gate: OA-1 for capture.
  - Demo: vi_capture --etl on a gold ETL; vi_telemetry_probe --list-sources --env; vi_recomp patch-plan.
- Wave 2, stand-in renderer + orchestrator core + B2 decoder + probe: refrender_core, tune_core, b2_decoder, hw_probe_p1.
  - Gate: OA-3 for b2_decoder. OA-5 is recommended.
  - Demo: refrender --bench-frames 600; hw_probe --only phase1.
- Wave 3, CLI + renderer features + B2 IR/interpreter + B1 bridge: tune_cli, refrender_features, b2_ir, b1_bridge.
  - Demo: vi_tune doctor; vi_tune sweep refrender --capture inproc; vi_isa_bridge load.
- Wave 4, privileged end-to-end validation + B2 backend: a_validation, b2_backend.
  - Gate: OA-4.
- Wave 5, measured campaign, including the optional GTA V Enhanced rehearsal: campaign.
  - Gates: OA-6, OA-4, and OA-7 for the rehearsal.

OTHER DESIGN CORRECTIONS ADOPTED (details are in the component specs)
- Gold-ETL test: capture adds track_gpu_video, track_input and track_pc_latency, derived from each gold CSV header exactly as Tests/PresentMon.cpp:250-288 does. It also adds a process-name map from DequeueProcessEvents, and reimplements three string formatters (MIT).
- Vendored PresentMon code builds with /W0 because WinAPI.h:4 redefines _WIN32_WINNT. The include-closure check now also covers angle-bracket includes.
- The PresentMon log shim has no link dependency on vi_core.
- capture's stop() keeps reading for the 2 s deferral window before stopping. Stale ETW sessions are stopped only when their PID is dead. The library installs no signal handlers.
- B1 RCP/RSQRT replacement: saves MXCSR, masks all floating-point exceptions and forces DAZ and FTZ, then restores MXCSR bit for bit. RCPPS raises no exceptions; DIVPS raises them (felixcloutier).
- B1 CPU-state test harness: runs on its own stack, randomises only the arithmetic RFLAGS bits, and keeps all MXCSR exception masks set.
- B2 corpus: replaces OpenCL library calls with compiler builtins; probes each builtin and flag, recording any it drops; tests assert zero undefined symbols and no s_swappc/s_setpc.
- GTA V manifests: ship no unsourced constants. Learn mode fills them from observation on this machine.
- Power-mode changes and background shaping are opt-in and show a dry-run diff first.
- vi_tune never launches anything while elevated, except a manual launch by the owner.
- Statistics: 6 paired blocks (a 5-block sign-flip test can never reach p < 0.05), Hodges-Lehmann shift with an exact interval, Holm correction, a minimum number of slowest frames before reporting a low, a null-workload noise floor, and a calibration kernel as a thermal covariate.
- Benchmarks run a fixed number of frames. Objectives account for frame generation. Refresh period never comes from DWM timing.
- vi::json gains clone() because copies share arrays and objects (json.h:22-23). The undo journal tolerates a torn last line. Crash tests use TerminateProcess, not std::exit.
- The run is checked for settings drift afterwards and records an environment fingerprint (HAGS via D3DKMT capability query 70, HwSchEnabled), an OneDrive warning, and a fuller list of processes excluded from shaping.

MEASURED FACTS USED (config/hardware_profile.json)
- WaveLaneCountMin/Max 16/32 (:1066-1067), so [WaveSize(32)] is mandatory in the B2 backend.
- AtomicInt64OnGroupSharedSupported is false (:1127).
- EnhancedBarriersSupported is true (:1143).
- Display mode is 60 Hz, but DWM timing reports 100 Hz (:2358-2361).
- On a trivial vsync workload the display interval p50 is 16.6659 ms, with 5 repeated-vblank gaps in 600 frames and a display-cadence 1% low of 32.7 fps.

SCOPE
- No leaked or pirated builds, NDA SDKs, decryption, injection, VM_* rights or debugger attachment.
- Implementers follow docs/SCOPE_AND_LEGAL.md: GPL code is read for ideas and never copied. The integration step in wave 0 aligns docs/ARCHITECTURE.md:20 with that rule.

## 2. Wave plan

| Wave | Components | Est. LOC | Tracks |
|---|---|---|---|
| 0 | `p1_scaffold`, `vendor_intake`, `b2_corpus` | 3,450 | B, shared |
| 1 | `capture`, `telemetry`, `procctl`, `b1_patcher` | 11,800 | A, B |
| 2 | `refrender_core`, `tune_core`, `b2_decoder`, `hw_probe_p1` | 12,500 | A, B, shared |
| 3 | `tune_cli`, `refrender_features`, `b2_ir`, `b1_bridge` | 9,900 | A, B |
| 4 | `a_validation`, `b2_backend` | 4,100 | A, B |
| 5 | `campaign` | 300 | shared |

Total estimated size: **42,050 lines** across 18 components.

Dependency overview:

| Component | Track | Wave | Depends on | Est. LOC |
|---|---|---|---|---|
| `p1_scaffold` | shared | 0 | — | 1700 |
| `vendor_intake` | shared | 0 | — | 450 |
| `b2_corpus` | B | 0 | — | 1300 |
| `capture` | A | 1 | `p1_scaffold`, `vendor_intake` | 3000 |
| `telemetry` | A | 1 | `p1_scaffold`, `vendor_intake` | 3000 |
| `procctl` | A | 1 | `p1_scaffold` | 2600 |
| `b1_patcher` | B | 1 | `p1_scaffold` | 3200 |
| `refrender_core` | B | 2 | `p1_scaffold`, `vendor_intake` | 4300 |
| `tune_core` | A | 2 | `p1_scaffold`, `capture`, `telemetry`, `procctl` | 5000 |
| `b2_decoder` | B | 2 | `p1_scaffold`, `vendor_intake`, `b2_corpus` | 2500 |
| `hw_probe_p1` | shared | 2 | `p1_scaffold`, `capture`, `telemetry`, `procctl` | 700 |
| `tune_cli` | A | 3 | `tune_core`, `refrender_core`, `capture`, `telemetry`, `procctl` | 1900 |
| `refrender_features` | B | 3 | `refrender_core` | 1900 |
| `b2_ir` | B | 3 | `b2_decoder`, `b2_corpus` | 3500 |
| `b1_bridge` | B | 3 | `b1_patcher`, `p1_scaffold` | 2600 |
| `a_validation` | A | 4 | `capture`, `telemetry`, `procctl`, `refrender_core`, `refrender_features`, `tune_cli` | 900 |
| `b2_backend` | B | 4 | `b2_ir`, `b2_decoder`, `p1_scaffold` | 3200 |
| `campaign` | shared | 5 | `a_validation`, `b2_backend`, `hw_probe_p1`, `tune_cli`, `refrender_features`, `telemetry`, `capture`, `procctl` | 300 |

## 3. Components

### `b2_corpus` — Track B, wave 0

- **Owned paths:** tools/gpu_corpus/**; tests/gpu_corpus/**; tests/python/test_gpu_corpus.py
- **Depends on:** —
- **Privileges:** None. Regeneration needs the existing WSL. ctest does not, because the outputs are committed.
- **Estimated size:** 1300 lines
- **External inputs:**
  - The owner's existing WSL2 Ubuntu with clang-18/llvm-18 for amdgcn (verified 2026-12-09 in STATE.md). Whether ld.lld-18 is present is UNVERIFIED; if absent, the corpus keeps ET_REL objects (OA-8).

**Spec.**

GOAL
A legitimate, reproducible gfx1030 wave32 corpus compiled from our own OpenCL C kernels, with committed objects and C++ references, so B2 tests are hermetic.

(1) Kernels: tests/gpu_corpus/kernels/*.cl, our own code, at least 15
- k00_fill_u32, k01_vec_add_i32, k02_saxpy_f32
- k03_int_alu: add/sub/mul_lo/mul_hi/shl/lshr/ashr/and/or/xor/min/max, and bitfield extract via shifts
- k04_f32_alu, k05_i64_alu, k06_divergent_if, k07_nested_loop_divergent
- k08_lds_reduce, k09_atomic_add_global (32-bit only)
- k10_wave_builtins, k11_bpermute, k12_struct_kernarg, k13_multi_dim, k14_f16_convert
- No 64-bit LDS atomics: AtomicInt64OnGroupSharedSupported is false (config/hardware_profile.json:1127).

(2) No library calls under -nogpulib
Without device libraries, OpenCL library calls fail at ld.lld --no-undefined (docs/research/2026-12-09_phase1_research.json:530; PHASE1_RESEARCH_DIGEST.md:251), and STATE.md records get_global_id compiling to an unresolved call. The shim tests/gpu_corpus/vi_amdgcn.h maps everything the kernels use to compiler builtins:
- IDs: __builtin_amdgcn_workitem_id_x/y and __builtin_amdgcn_workgroup_id_x/y.
- Math: __builtin_fmaf, __builtin_fminf, __builtin_fmaxf, __builtin_floorf, __builtin_fabsf, __builtin_copysignf.
- Barrier: __builtin_amdgcn_fence(__ATOMIC_RELEASE, 'workgroup'), then __builtin_amdgcn_s_barrier(), then __builtin_amdgcn_fence(__ATOMIC_ACQUIRE, 'workgroup').
- Atomics: __atomic_fetch_add(p, v, __ATOMIC_RELAXED).
- Wave operations: __builtin_amdgcn_readfirstlane, __builtin_amdgcn_ballot_w32, __builtin_amdgcn_ds_bpermute.
Kernels call only the shim. Every builtin is a CANDIDATE:
- build_corpus.py --probe test-compiles one tiny kernel per builtin.
- A kernel whose builtin fails is dropped, and the drop is recorded in the manifest. Nothing is kept silently.
- Local size is passed as an explicit argument, so there is no dependency on the dispatch pointer.

(3) References: tests/gpu_corpus/ref/<k>.h
- Header-only void ref_<k>(const Args&, std::span<...> buffers, Grid), with the same operation order and float for f32.
- Each kernel has a ulp_budget in the manifest (0 for integer kernels).

(4) tools/gpu_corpus/build_corpus.py (python -I, stdlib only)
- Base command, as verified in STATE.md: wsl.exe -e clang-18 -x cl -cl-std=CL2.0 -target amdgcn-amd-amdhsa -mcpu=gfx1030 -nogpulib -O3 -c, plus -include vi_amdgcn.h.
- The flags -mcode-object-version=5 and -mno-wavefrontsize64 are UNVERIFIED on this WSL. --probe tests each one:
  - if -mcode-object-version=5 is rejected, the tool FAILS, because the descriptor/metadata parser targets code-object version 5;
  - if -mno-wavefrontsize64 is rejected, it is dropped, and the manifest names the descriptor's ENABLE_WAVEFRONT_SIZE32 bit as the wave32 evidence.
- Windows paths go through wsl.exe -e wslpath.
- Links to ET_DYN with ld.lld-18 when wsl.exe -e which ld.lld-18 succeeds. Otherwise it keeps ET_REL and records e_type.
- llvm-objdump-18 -d --mcpu=gfx1030 writes out/<k>.s; llvm-readobj-18 --notes --symbols --sections writes out/<k>.notes.txt.
- manifest.json:
  - toolchain versions, the exact flags and the probe results;
  - per kernel: name, .cl file and its sha256, object and its sha256, e_type, kd_symbol;
  - per kernel: args [{name, kind buffer|scalar|struct, size, offset}], workgroup_size, grid, seeds [1,2,3], ref, ulp_budget, and dropped[] with reasons.
- --build compiles twice and asserts byte-identical outputs. --check (the default, no WSL) only verifies hashes.
- After regenerating, it prints a reminder to run wsl --shutdown, because the WSL VM is benchmark noise.

(5) Committed: out/*.hsaco or *.o, *.s, *.notes.txt and manifest.json. All of it is our own compiled code.

TESTS: tests/python/test_gpu_corpus.py
- Every manifest entry's files exist and their hashes match.
- Each object has ELF64 magic, EI_CLASS 2 and e_machine 224 (EM_AMDGPU, AMDGPUUsage).
- Each kernel symbol has an s_endpgm in its .s.
- The manifest kernel set equals kernels/*.cl minus the recorded drops.
- ZERO undefined (UND) symbols in every symbol table.
- No s_swappc_b64 or s_setpc_b64 in any .s.
- build_corpus.py --check exits 0.
- At least 12 kernels survive the probe, so the corpus cannot be vacuous.

MUST-RUN (W0): python_tools.

### `p1_scaffold` — Track shared, wave 0

- **Owned paths:** CMakeLists.txt; tests/CMakeLists.txt; tests/integration/CMakeLists.txt (new); tools/CMakeLists.txt; tools/hw_probe/CMakeLists.txt (new: hw_probe build lines moved verbatim); cmake/ViShaders.cmake (new); .gitignore; src/core/** (incl. src/core/CMakeLists.txt); tests/unit/core/**; src/runtime/thread_policy.cpp; src/runtime/include/vi/runtime/thread_policy.h; tests/unit/runtime/test_thread_policy.cpp; src/gpu/CMakeLists.txt; src/gpu/caps.cpp; src/gpu/include/vi/gpu/caps.h; src/gpu/include/vi/gpu/d3d12_common.h; src/gpu/device.cpp; tests/unit/gpu/test_gpu_device.cpp; src/gpu_ext/CMakeLists.txt; src/gpu_ext/frame_stats.cpp (deleted); src/gpu_ext/include/vi/gpu_ext/frame_stats.h; tools/ci/** (new); config/must_run.json (new); tests/python/test_check_must_run.py (new)
- **Depends on:** —
- **Privileges:** None. Standard user at medium integrity.
- **Estimated size:** 1700 lines

**Spec.**

PURPOSE
Let every Phase 1 component build and test in isolation with no later edits to shared files. Provide shared utilities once. Provide the machine-checked must-run gate.
This component does NOT touch src/recompiler/mini_json.*: b1_patcher retires it in wave 1. Deleting it here would break test_cfg.cpp:12,208-211, test_compat.cpp:10,175-177 and test_lift_diff.cpp:18,226.

(1) Root CMakeLists.txt
- Right after project(), at top-level file scope: if(VI_BUILD_RECOMPILER) enable_language(ASM_MASM) endif(), then message(STATUS 'VI: MASM ${CMAKE_ASM_MASM_COMPILER}').
  - Why here: CMakeLists.txt:1 pins cmake_minimum_required(VERSION 3.28), so policy CMP0220 (new in 4.5) behaves the old way. A language then has to be enabled in the highest directory common to all targets that use it directly or through link dependencies (.venv/Lib/site-packages/cmake/data/share/cmake-4.5/Help/policy/CMP0220.rst).
  - cpu_state_x64.asm (b1_patcher) lives in vi_recomp and is consumed by src/isa_bridge and tests.
  - ml64.exe exists at C:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.51.36231/bin/Hostx64/x64/.
- New options, all default ON: VI_BUILD_CAPTURE, VI_BUILD_TELEMETRY, VI_BUILD_PROCCTL, VI_BUILD_REFRENDER, VI_BUILD_ISA_BRIDGE, VI_BUILD_GPU_XLAT, VI_BUILD_TUNE, VI_BUILD_TUNE_CLI.
- After the recompiler block, add these in order, each guarded by if(VI_BUILD_X AND EXISTS ${CMAKE_SOURCE_DIR}/src/<d>/CMakeLists.txt): src/capture, src/telemetry, src/procctl, src/refrender, src/isa_bridge, src/gpu_xlat, src/tune. The order matters because later directories check whether earlier targets exist.
- include(cmake/ViShaders.cmake) right after include(cmake/ViDeps.cmake).

(2) tests/CMakeLists.txt
- Extend the foreach at :3-8 to: runtime gpu gpu_ext recompiler capture telemetry procctl refrender isa_bridge gpu_xlat tune tune_cli.
- Register the new core tests listed in TESTS.
- New tests/integration/CMakeLists.txt: file(GLOB LIST_DIRECTORIES true) over the child directories, sorted, then add_subdirectory for each one that contains a CMakeLists.txt. tests/CMakeLists.txt already includes integration/ when that file exists.

(3) tools/CMakeLists.txt (frozen after wave 0)
- Move the hw_probe block verbatim into tools/hw_probe/CMakeLists.txt and call add_subdirectory(hw_probe) under the same condition.
- Append: if(VI_BUILD_TUNE AND VI_BUILD_TUNE_CLI AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/vi_tune/CMakeLists.txt) add_subdirectory(vi_tune) endif().

(4) cmake/ViShaders.cmake
- vi_compile_hlsl(<out_headers_var> GEN_DIR <dir> SOURCE_DIR <dir> SHADERS 'name|profile|entry[|base]'... [EXTRA_ARGS ...]).
- It is the loop now at src/gpu/CMakeLists.txt:16-58, unchanged: dxc -HV 2021 -WX -O3; Debug adds -Zi -Qembed_debug, other configs add -Qstrip_debug -Qstrip_reflect; outputs -Fh <name>.h -Vn g_<name>; depends on *.hlsli.
- src/gpu/CMakeLists.txt calls it.
- Acceptance: the sha256 of every generated vi_gpu_shaders/*.h is identical before and after (both lists go in the wave report).

(5) vi_add_test (src/core/CMakeLists.txt; today it accepts only SOURCES/LIBS/LABELS)
- New keywords, backward compatible: flags RUN_SERIAL and AGILITY; one-value TIMEOUT; multi-value DEFINITIONS, INCLUDES and ENVIRONMENT.
- AGILITY links vi::agility_sdk, calls vi_copy_runtime_dlls, and also calls vi_gpu_ext_deploy when if(COMMAND vi_gpu_ext_deploy) is true.
- The test's .cpp still contains VI_D3D12_AGILITY_SDK_EXPORTS() exactly once (d3d12_agility.h rule).

(6) vi_core additions (namespace vi; /W4 clean; vi_core privately links bcrypt, shell32 and ole32)
(a) vi/core/frame_stats.h, namespace vi::stats
- Move FrameTimeStats, percentile_sorted, compute_frame_time_stats and to_json out of vi_gpu_ext with identical semantics: nearest rank; 1%/0.1% low = 1000 / mean of the slowest ceil(p*n) (frame_stats.h:4-8).
- Add size_t tail_count(size_t n, double pct) and bool tail_sufficient(size_t n, double pct, size_t min_tail = 20).
- vi/gpu_ext/frame_stats.h becomes using-declarations in vi::gpu_ext, so the unqualified to_json in frame_pacing.cpp:209,291 still resolves through ADL.
- Remove frame_stats.cpp from vi_gpu_ext.
(b) vi/core/json_read.h
- std::expected<json::Value, json::ParseError{std::string message; size_t offset;}> json::parse(std::string_view, ParseOptions{max_depth=64; max_bytes=64 MiB; reject_duplicate_keys=true;}).
- A strict RFC 8259 parser written fresh.
- Integers become int64 if they fit, uint64 if above INT64_MAX, otherwise double.
- Typed accessors on Value: as_bool, as_int64, as_uint64, as_double (each returns optional); as_string, as_array, as_object (each returns a const pointer).
- Aliasing fix: Value holds arrays and objects in shared_ptr (json.h:22-23) and operator[] mutates in place (json.cpp:8-15), so after Value b = a; b['k'] = x; a changes too. Add Value clone() const (deep copy) plus a header warning. Every consumer that edits a copy must call clone().
(c) vi/core/csv.h
- Writer: header plus per-row column-count check, RFC 4180 quoting, doubles via std::to_chars shortest round-trip, NaN written as NA.
- Reader: quoted fields, CRLF/LF, UTF-8 BOM skip, header-name-to-index map, row callback.
(d) vi/core/sha256.h
- BCryptCreateHash, BCryptHashData and BCryptFinishHash with BCRYPT_SHA256_ALG_HANDLE, streaming in 64 KiB blocks. Returns lowercase hex.
(e) vi/core/fs.h
- known_folder(Documents|LocalAppData) via SHGetKnownFolderPath, then CoTaskMemFree.
- data_dir(): %VI_NATIVE_DATA_DIR% if set, otherwise LocalAppData/VI-Native. Tests always set the variable to a temp dir, so no test touches real user directories.
- atomic_write: write a temp file in the same directory with FILE_FLAG_WRITE_THROUGH, call FlushFileBuffers, then ReplaceFileW if the target exists, else MoveFileExW(MOVEFILE_WRITE_THROUGH).
- read_file(path, max_bytes).
- is_under_onedrive(path): true when the path lies under the root named by the OneDrive, OneDriveConsumer or OneDriveCommercial environment variable. Documented as a heuristic.
(f) vi/core/undo_journal.h, class UndoJournal(dir = data_dir()/journal)
- Records go to an append-only journal.jsonl.
- record(kind, key, before, after) returns an id. The record is written and flushed BEFORE the change is applied.
- mark_restored(id), pending(), register_restorer(kind, fn), restore_all() returning per-entry results.
- A torn last line is ignored and reported as torn. This is safe: the record is flushed before the change, so a torn record means the change never happened.
(g) vi/core/win.h
- UniqueHandle, UniqueModule, win32_error_string(DWORD).
- to_utf8/to_wide move here from vi::gpu. d3d12_common.h keeps using ::vi::to_utf8; using ::vi::to_wide;, and device.cpp drops its definitions (:28,:37).

(7) vi_runtime: process knobs that take a handle (NativeHandle; nullptr means the current process)
- set/get_process_default_cpu_sets: SetProcessDefaultCpuSets / GetProcessDefaultCpuSets.
- set/get_process_power_throttling(handle, ProcessPowerPolicy): SetProcessInformation / GetProcessInformation with ProcessPowerThrottling.
- set/get_priority_class.
- set/get_process_memory_priority: ProcessMemoryPriority; MEMORY_PRIORITY_LOW = 2.
- All return bool or optional plus a uint32_t win32 error out-parameter, matching thread_policy.h.
- The existing set_process_power_policy/get_process_power_throttling forward with nullptr.

(8) vi_gpu caps
- Query D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS (= 72, Agility d3d12.h:2780; struct :42923-42928 with MaxGroupSharedMemoryPerGroupCS/AS/MS).
- Caps JSON key variable_groupshared_limits; caps summary key max_groupshared_cs_bytes, null when the query fails.

(9) .gitignore
- Add runs/ and config/games/*.local.json. Learned paths contain the user name.

(10) Must-run gate
- tools/ci/check_must_run.py (python -I, stdlib xml.etree): --junit <ctest --output-junit file> --wave W<n> [--gate OA-x]...
- Every test listed for that wave (and for the gates given) must exist and have status passed. Skipped, not run, failed or missing tests make it exit 1 with the list of offenders.
- config/must_run.json holds the MUST-RUN lists of every component in this design, keyed by wave, each entry {test, gate|null}.

TESTS (correctness only)
- test_core_json_read:
  - 30 fixtures round-trip through dump then parse;
  - invalid inputs report the exact byte offset; depth 65 is rejected;
  - a value above INT64_MAX parses as uint64; a duplicate key is rejected;
  - after clone() a mutation leaves the original unchanged, while a plain copy aliases (this documents the current semantics).
- test_core_csv: quoting round-trip with commas, quotes and newlines; a BOM'd 3-line PresentMon-style fixture.
- test_core_sha256: 'abc' = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad and '' = e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855 (FIPS 180-2).
- test_core_fs: atomic_write replaces and creates and leaves no *.tmp; data_dir honours VI_NATIVE_DATA_DIR.
- test_core_undo_journal: pending -> restored survives a reopen; a truncated last line is reported as torn and is not restored.
- test_core_stats: results identical to the pre-move implementation on 5 fixtures; tail_sufficient at its boundaries.
- test_runtime_thread_policy: each new knob round-trips on the current process and is then restored.
- test_gpu_device: caps JSON has variable_groupshared_limits.
- tests/python/test_check_must_run.py: synthetic JUnit containing passed, skipped and missing tests.

MUST-RUN (W0): all 35 Phase 0 ctest targets (including python_tools) plus every test above.
ACCEPTANCE: a full devenv build release with 0 warnings; configure prints the MASM compiler; shader header hashes are identical; check_must_run --wave W0 exits 0.

### `vendor_intake` — Track shared, wave 0

- **Owned paths:** third_party/** (git-ignored); security/audit_reports/GameTechDev__PresentMon.json; security/audit_reports/GPUOpen-Tools__isa_spec_manager.json; security/DEPENDENCY_AUDIT_LOG.jsonl; security/DEPENDENCY_AUDIT.md; tools/fetch_deps.py; config/deps.manifest.json; config/deps.lock.json; tests/python/test_fetch_deps_gpuopen.py
- **Depends on:** —
- **Privileges:** None. Standard user. Network access only through tools/fetch_deps.py (the official channel) and only after OA-3. The Defender scan uses the existing MpCmdRun path in audit_repo.py.
- **Estimated size:** 450 lines
- **External inputs:**
  - OA-1: owner approves deleting Tools/PresentBench.exe and Tools/awk.exe from the quarantined PresentMon copy, or approves promote --force --justification
  - OA-2: owner picks the PresentMon pin: HEAD 02aa0982 (2.7.0-dev) or a re-clone of tag v2.6.1 through the quarantine procedure
  - OA-3: owner approves a trust-on-first-use fetch of AMD_GPU_MR_ISA_XML_2026_08_06.zip (AMD publishes no hash) through tools/fetch_deps.py

**Spec.**

Every sub-step has a named gate. If a gate is not met, only that sub-step is left undone and the report says so. Its consumers then move to the next wave (rule R6).

(1) PresentMon (third_party/_quarantine/GameTechDev__PresentMon, MIT, LICENSE.txt:1-19)
- The current audit verdict is BLOCK with 2 HIGH findings of type prebuilt_executable (security/audit_reports/GameTechDev__PresentMon.json): Tools/PresentBench.exe and Tools/awk.exe. Neither file is under PresentData/, IntelPresentMon/CommonUtilities/, Provider/ or Tests/Gold.
- Gate OA-1: delete both files, or run audit_repo.py promote --force --justification, which audit_repo.py supports at :1104-1111.
- Gate OA-2: pin choice. A v2.6.1 re-clone follows the CLAUDE.md quarantine procedure: shallow, no submodules, no LFS smudge.
- Then run .venv/Scripts/python.exe -I security/audit_repo.py GameTechDev__PresentMon --defender. Expect 0 HIGH. Review the 19 MEDIUM findings; AGENTS.md is untrusted data.
- Then run audit_repo.py promote GameTechDev__PresentMon. Promotion neutralises AGENTS.md and moves the tree to third_party/GameTechDev__PresentMon.
- Record in DEPENDENCY_AUDIT.md:
  - the pinned commit and its unreleased status;
  - the subset Phase 1 uses: PresentData, CommonUtilities/mc plus small headers, Provider, Tests/Gold;
  - that IntelPresentMon/ControlLib/igcl/igcl_api.h:1-9 is Intel-proprietary. vi_telemetry uses only that header, on Intel hardware, and it is never committed because third_party/ is git-ignored.

(2) isa_spec_manager
- The audit already passes with 0 findings. Promote GPUOpen-Tools__isa_spec_manager (MIT, HEAD 720736542c71).
- Record that its bundled tinyxml2 8.0.0 is used only inside the test-only oracle library, never on a runtime path. Re-check its CVE status when writing the record.

(3) New 'gpuopen' kind in tools/fetch_deps.py. The code and tests are always written; the fetch runs only after OA-3.
- GET https://gpuopen.com/download/machine-readable-isa/latest/. Follow redirects only within gpuopen.com.
- Require the final name AMD_GPU_MR_ISA_XML_2026_08_06.zip and Content-Length 2294639 (from the research HEAD request).
- Compute sha256. The first fetch pins it in config/deps.lock.json with tofu:true and the source URL. Every later fetch must match or fail.
- Run the Defender scan, then extract with the existing safe_extract (tools/fetch_deps.py:65) into third_party/amd_isa_xml/. Record each member's name and sha256 in the lock.
- Read the licence inside the zip and the XML <Document>/<License> elements, and write it into DEPENDENCY_AUDIT.md.
- Record a documented exception there: the pin is trust-on-first-use because AMD publishes no hash, while CLAUDE.md requires verified hashes or signatures.
- Give the integration step a correction for docs/KNOWLEDGE_INDEX.md:112, whose MIT claim currently comes only from third parties.

(4) Tests: tests/python/test_fetch_deps_gpuopen.py (no network; monkeypatched opener)
- The manifest schema accepts 'gpuopen'.
- A cross-host redirect is rejected.
- A Content-Length or file-name mismatch is rejected.
- The TOFU pin is written once, and a second fetch with different bytes fails.
- Zip-slip, absolute-path and drive-letter members are rejected.
- The existing pytest suite (test_audit_repo, test_ingest_dump, test_ingest_ref_docs) still passes.

MUST-RUN (W0): python_tools.

OUTPUTS LATER WAVES DEPEND ON
- third_party/GameTechDev__PresentMon: needed by capture, telemetry's IGCL source and refrender's markers.
- third_party/GPUOpen-Tools__isa_spec_manager: needed by the b2_decoder oracle.
- third_party/amd_isa_xml: needed by b2_decoder.

### `b1_patcher` — Track B, wave 1

- **Owned paths:** src/recompiler/** (all, including deleting mini_json.{h,cpp} and adding patcher/x64_emit/cpu_state files); tests/unit/recompiler/**
- **Depends on:** p1_scaffold
- **Privileges:** None.
- **Estimated size:** 3200 lines

**Spec.**

(0) Retire mini_json (moved here from wave 0, which keeps wave 0 buildable)
- Migrate host_features.cpp:7,241-263 and tests/unit/recompiler/test_cfg.cpp:12,208-211, test_compat.cpp:10,175-177 and test_lift_diff.cpp:18,226 to vi::json::parse (from p1_scaffold).
- Keep every form HostFeatures::from_json_text accepts (compat.h:45).
- Then delete mini_json.{h,cpp} and remove them from CMake.
- Link vi_runtime when the target exists; it is needed for the CPUID profile.

(1) Compat taxonomy (compat.cpp)
- New SemanticHazard 'vendor-approx-reciprocal' for RCPPS, RCPSS, RSQRTPS, RSQRTSS, VRCPPS, VRCPSS, VRSQRTPS and VRSQRTSS. Severity Warning: they run on Intel but give results that differ from AMD. They are not flagged today.
- Strategy follows the existing patch_strategy rule (compat.cpp:213-215).
- Existing findings are kept: clzero and monitorx (MissingFeature via ISA set, :45, :47), tls_segment (Virtualize, :310), cpuid/rdtsc/rdtscp (Virtualize) and syscall (HleDispatch).
- Update the canonical-name comment in compat.h.

(2) API: vi/recomp/patcher.h
- enum class RcpPolicy : uint8_t {IeeeDeterministic}. An AMD-table policy is deferred because there is no AMD hardware to generate tables.
- CpuidLeaf.
- PatchPolicy {rcp, virtualize_cpuid=true, cpuid_profile, rebase_tsc=true, guest_tsc_hz=0, allow_veh_traps=true, guest_has_red_zone=false}.
- PatchMethod {InlineRewrite, Trampoline, VehTrap, Refused}.
- PatchSite.
- PatchPlan {sites, trampoline_bytes_upper_bound, data_bytes, counts(), to_json()}.
- plan_patches(Image, Program, ScanReport, PatchPolicy).
- TrampolineInfo {begin, end, guest_function, stack_bytes, prolog_size}: b1_bridge uses this for unwind data.
- EmittedPatches {image_writes, region, region_base, trampolines, veh_sites, data_offset}.
- emit_patches(Image, PatchPlan, PatchPolicy, region_base, capacity).

(3) Span rules
- Grow the span over whole instructions inside the site's basic block, forward then backward, until it is at least 5 bytes.
- Reject a span that contains any branch target other than its own start (block starts and jump-table targets from cfg.h), or that contains call, ret or an indirect branch.
- Re-encode relative branches and RIP-relative operands with ZydisEncoderDecodedInstructionToEncoderRequest and ZydisEncoderEncodeInstructionAbsolute (third_party/zydis/include/Zydis/Encoder.h:449, :429). Refuse if the result is out of rel32 reach.
- The site becomes jmp rel32 plus NOP fill; the trampoline ends with a jmp back to span_end.
- If no span fits: VehTrap, but only for EXTRQ/INSERTQ (the existing sse4a VehBridge); otherwise Refused with a reason.
- Register-form EXTRQ/INSERTQ with guest_has_red_zone is Refused, because the Windows VEH writes below RSP.

(4) Replacement code (x64_emit.cpp; the host has BMI2 and AVX2, no AVX-512)
- STACK: a trampoline that needs memory starts with lea rsp,[rsp-K] (LEA does not touch flags). K is the scratch size rounded to 16 bytes, plus 128 for red-zone guests. Scratch is saved and restored with mov. It ends with lea rsp,[rsp+K] and never writes below RSP. TrampolineInfo records K and the prolog length.
- FLAGS: any flag-writing instruction (AND/OR for the INSERTQ merge, AND for CLZERO) is wrapped in PUSHFQ/POPFQ inside the K area.
- MXCSR INVARIANT (corrected): after every replacement, MXCSR equals its pre-site value bit for bit, sticky flags included. Floating-point sequences use STMXCSR [rsp+m]; LDMXCSR [rip+kTempMxcsr]; ...; LDMXCSR [rsp+m].
- RCP/RSQRT under IeeeDeterministic:
  - kTempMxcsr = 0x9FC0: FTZ (bit 15), all six exception masks (0x1F80), DAZ (bit 6), round-to-nearest.
  - Why: RCPPS and RSQRTPS raise no SIMD exceptions, treat denormal sources as 0.0, flush tiny results to 0.0 and return signed infinity for 0.0 (felixcloutier.com/x86/rcpps and /rsqrtps). DIVPS raises Overflow, Underflow, Invalid, Divide-by-Zero, Precision and Denormal (felixcloutier.com/x86/divps). Without the mask, a guest with ZM unmasked would fault on rcp(0) where native code never does.
  - Definition: rcp(x) = fl(1/x) and rsqrt(x) = fl(1/fl(sqrt(x))) evaluated under kTempMxcsr. +-0 and denormals give +-inf, tiny results give +-0, negative rsqrt gives the indefinite, NaN gives a quiet NaN.
  - This is deterministic and vendor-independent, but deliberately not bit-identical to either vendor's approximation (native relative error <= 1.5*2^-12).
  - The 1.0f constants sit 16-byte aligned in the data area. Scalar forms merge only the low lane; VEX forms follow the VEX upper-lane rules.
- EXTRQ/INSERTQ immediate forms, only when sse4a::host_has_sse4a() is false: MOVQ to a scratch GPR, then SHRX/SHLX (flag-free) with patch-time shift counts; the INSERTQ merge goes inside PUSHFQ. Results match the sse4a.h reference model for both halves (len 0 means 64; idx+len > 64 behaves as the model defines). Register forms use VehTrap.
- MONITORX becomes 0F 1F 00. MWAITX becomes F3 90 90.
- CLZERO: save xmm0 and a scratch GPR; PUSHFQ; scratch = rax AND ~63; POPFQ; PXOR xmm0,xmm0; 4 x MOVNTDQ [scratch+16i], xmm0; restore. CLZERO is weakly ordered, so no SFENCE is added (documented).
- CPUID: a lookup chain over the data-area table; an unknown leaf returns zeros. The default profile is host CPUID (vi::runtime::cpuid) with 0x80000001:ECX[6] (SSE4a) set when EXTRQ/INSERTQ emulation is active.
- RDTSC/RDTSCP: EDX:EAX = guest_base + ((tsc - host_base) * mult >> 32) via MULX, which does not touch flags. The loader writes the parameters into the data area. RDTSCP also sets ECX to the profile TSC_AUX.

(5) CPU-state harness: vi/recomp/cpu_state.h and cpu_state_x64.asm
- MASM. ASM_MASM is enabled in the ROOT CMakeLists.txt by p1_scaffold.
- struct CpuState {gpr[16]; rflags; mxcsr; alignas(32) ymm[16][32];}
- run_with_state(in, out, code):
  - saves the host's non-volatile GPRs and XMM6-15;
  - switches to a harness-owned 64 KiB stack. in.gpr[RSP] is ignored and out.gpr[RSP] is reported relative to the stack top. Code is entered by CALL with RSP = an aligned top minus 8, as at a normal function entry;
  - loads every other register, CALLs the code (which ends with RET), saves everything through RIP-relative globals, executes CLD, and restores the host.
  - It is single-threaded by design (documented).
- Random-state constraints in tests:
  - RFLAGS is randomised only in CF|PF|AF|ZF|SF|OF (0x8D5), with bit 1 set. TF, DF, AC and ID are always clear: TF single-steps, AC enables alignment faults, DF breaks the Win64 ABI.
  - MXCSR is randomised only in RC, DAZ, FTZ and sticky flags 0-5, with all exception masks set.

(6) CLI
- vi_recomp patch-plan <image> [--policy p.json] [--host-features f.json] --out plan.json

TESTS
Blobs and trampolines go into one vi::recomp::ExecBuffer, which keeps them within rel32 reach and W^X.
- test_recomp_patch_equiv: for each replacement class, 1000 seeded random states. Modelled outputs equal the reference: sse4a.h; the IeeeDeterministic model computed in C++ under _mm_setcsr(kTempMxcsr); the CPUID table; the TSC formula on the raw TSC captured in a debug slot.
- test_recomp_patch_invariants: RFLAGS, full MXCSR, RSP, every untouched GPR and the upper YMM halves are identical to the input.
- test_recomp_patch_unmasked: a deterministic case with MXCSR exception masks CLEARED and inputs 0, denormal and negative, run under __try/__except in a SEH helper TU. No exception; MXCSR unchanged.
- test_recomp_patch_spans:
  - a jcc target is never placed inside a span;
  - a RIP-relative load moved into a trampoline reads the same absolute address;
  - red-zone register-form EXTRQ is Refused with its reason.
- test_recomp_compat: the new mnemonics are classified correctly; the encodings are listed in the test.
- recomp_cli_patch_plan: patch-plan on guest_dll exits 0 and its JSON parses with vi::json::parse.

MUST-RUN (W1): every recompiler test. That is the existing 9 test executables and 7 CLI tests, now on vi::json, plus the new ones.

### `capture` — Track A, wave 1

- **Owned paths:** src/capture/** (incl. src/capture/cmake/ViPresentData.cmake, src/capture/pm_shim/**, src/capture/pm_adapter/**, src/capture/tool/**, src/capture/tools/pm_subset_lock.py); config/pm_subset.lock.json; tests/unit/capture/**
- **Depends on:** p1_scaffold, vendor_intake
- **Privileges:** Build and the offline gold-ETL tests need none: ETL replay needs no elevation (PresentMon MainThread.cpp:257-258). Live real-time ETW needs Performance Log Users (S-1-5-32-559) or elevation (Microsoft Learn StartTraceW). This token is a UAC-filtered admin and not a member, so live capture fails with ERROR_ACCESS_DENIED until OA-4. vi_capture never self-elevates.
- **Estimated size:** 3000 lines
- **External inputs:**
  - Promoted third_party/GameTechDev__PresentMon (vendor_intake, gates OA-1 and OA-2)
  - Live capture only: Performance Log Users membership or an elevated run (OA-4)

**Spec.**

(1) Vendoring: src/capture/cmake/ViPresentData.cmake
- If third_party/GameTechDev__PresentMon is absent, only the privilege probe and a CLI stub are built, and the gold test exits 77. That test is MUST-RUN, so wave 1 cannot close without OA-1 and OA-2.
- At configure time, copy into ${CMAKE_BINARY_DIR}/pm_subset/, keeping the layout:
  - PresentData/*.{cpp,hpp,h} and PresentData/ETW/*
  - IntelPresentMon/CommonUtilities/mc/*, minus FrameMetricsMemberMap.h
  - Hash.{h,cpp}, Meta.h, SampleStatistics.h, Qpc.{h,cpp}, Math.h, cnr/FixedVector.h, win/WinAPI.h
  - LICENSE.txt
- Overlay shims from src/capture/pm_shim/IntelPresentMon/CommonUtilities/ into the same tree:
  - log/Log.h: a pure no-op fluent pmlog_* with templated .pmwatch/.note/.hr and NO link dependency. Linking vi_core would leak vi_build_flags (src/core/CMakeLists.txt:3) into the vendored targets. An optional runtime sink is a function pointer that vi_capture installs.
  - Exception.h: Except<T> and ReportException without PresentMonAPI.h.
  - str/String.h: ToNarrow.
  - PrecisionWaiter.{h,cpp}: trivial.
- The overlay must be inside the staged tree because PresentData uses relative quoted includes (Debug.hpp:5), which MSVC resolves before any /I path.
- Guard (a): every staged file's sha256 must match config/pm_subset.lock.json. src/capture/tools/pm_subset_lock.py --update (python -I) generates that file for review. A mismatch is FATAL_ERROR.
- Guard (b), include closure: scan every #include "..." AND every #include <...> whose first path segment is PresentData/ or IntelPresentMon/. Examples: mc/*.cpp include <PresentData/PresentMonTraceConsumer.hpp>, and FrameMetricsMemberMap.h:6 includes <IntelPresentMon/PresentMonAPI2/PresentMonAPI.h>. Fail if any resolves outside pm_subset or is missing. The upstream root is never on an include path.

(2) Targets
- vi_pm_presentdata: STATIC, the 8 TUs from PresentData/CMakeLists.txt:1-60.
- vi_pm_metrics: STATIC, mc/*.cpp plus Hash.cpp and Qpc.cpp.
- Both vendored targets:
  - no vi_build_flags;
  - private defines _WIN32_WINNT=0x0601, NTDDI_VERSION=0x06010000, WIN32_LEAN_AND_MEAN, NOMINMAX, UNICODE, _UNICODE;
  - /W0 /permissive- /EHsc /utf-8, dynamic CRT, C++23;
  - link advapi32 and tdh.
  - Why /W0: win/WinAPI.h:4 unconditionally #defines _WIN32_WINNT 0x0603, which triggers C4005 against 0x0601. Vendored code is validated by the gold tests, not by our warning policy.
- vi_capture_pm_adapter: OBJECT, src/capture/pm_adapter/*.cpp, our own code. These are the only TUs that include PresentData or mc headers. Same defines as the vendored targets, /W4 /permissive-, staged directories as SYSTEM includes (CMake emits -external:I and -external:W0 for MSVC, Modules/Compiler/MSVC.cmake:22-23).
- vi_capture: STATIC, links vi_build_flags, vi_core, vi_runtime, the adapter objects and both vendored libraries. Public headers use only our own types.

(3) Public API: vi/capture/capture.h, namespace vi::capture
- enum class CapturePrivilege : uint8_t {Elevated, PerfLogUsers, None}
- struct PrivilegeReport {level; bool elevated, perf_log_users_member, admin_deny_only; std::string owner_action;}
- PrivilegeReport probe_capture_privilege(): CreateWellKnownSid(WinBuiltinPerfLoggingUsersSid) then CheckTokenMembership; GetTokenInformation(TokenElevation).
- struct CaptureConfig:
  - std::vector<uint32_t> target_pids; std::wstring session_name, default L"VI-Capture-<ownpid>"; std::filesystem::path etl_in, empty meaning real-time;
  - bool track_display=true, track_gpu=true, track_gpu_video=false, track_input=true, track_frame_type=true, track_app_timing=true, track_pc_latency=false, track_pso=true;
  - size_t ring_size=4096; double deferral_s=2; uint32_t poll_ms=100.
  - These map 1:1 onto PMTraceConsumer mTrackDisplay, mTrackGPU, mTrackGPUVideo, mTrackInput, mTrackFrameType, mTrackAppTiming, mTrackPcLatency and mTrackD3D12ShaderCompilation (PresentMonTraceConsumer.hpp:340-351).
  - mTrackGPUVideo changes what GPUDuration means (:183-184), so MsGPUBusy depends on it.
- struct FrameRecord: one field per gold CSV column (Tests/Gold/test_case_0.csv:1, Application through MsInstrumentedLatency), plus app_frame_id, displayed, dropped, is_app_frame, screen_qpc, present_start_qpc, pso_compile_count. NaN is written as NA.
- struct Health {events_lost, buffers_lost, overflowed_presents, max_buffer_fill_pct; bool valid() const;}
- class EtwPresentCapture:
  - start(const CaptureConfig&); add_target_pid(uint32_t); size_t poll(std::vector<FrameRecord>&);
  - stop(std::optional<int64_t> drain_until_qpc); Health health() const; process_names().
- stop_stale_sessions(prefix = L"VI-Capture-"):
  - QueryAllTracesW, then stop a session only if its name is prefix+<pid> AND that pid is not running, or is running with an image other than vi_*.exe.
  - A live second instance is never killed.
- Window helpers: app cadence uses PresentStartTime in [qpc_b, qpc_e); display cadence uses screen QPC in [qpc_b, qpc_e).

(4) Implementation
- Consumer: PMTraceConsumer(ring_size) with the flags above.
  - mFilteredProcessIds=true and AddTrackedProcessForFiltering(pid), which is guarded by a shared_mutex and safe at runtime.
  - mDeferralTimeLimit = deferral_s x QPC frequency.
- Session: PMTraceSession with s.mPMConsumer=&c, then Start(etl or nullptr, name). On ERROR_ALREADY_EXISTS: stop_stale_sessions once, retry once.
- Thread 1 runs ProcessTrace(&s.mTraceHandle, 1, 0, 0).
- Thread 2, every poll_ms:
  - DequeueProcessEvents builds the pid-to-image map for the Application column ('<unknown>' if absent).
  - DequeuePresentEvents, then FrameData::CopyFrameData, then UnifiedSwapChain::ProcessPresent(QpcConverter, FrameData) per (pid, swapchain).
  - Map the result to FrameRecord, replicating the console's default-metric column derivation (PresentMon/OutputThread.cpp:427, 495-535).
- The PresentMode, Runtime and FrameType string columns are console code (PresentMon/CsvOutput.cpp:25, 39, 54), outside the staged subset. Reimplement them in pm_adapter/strings.cpp with identical strings and an MIT attribution.
- stop(drain_until_qpc): keep polling until every present with PresentStartTime < drain_until_qpc is complete, or until deferral_s + 2 x poll_ms has passed, then stop the session.
- Health: QueryEtwStatus (PresentMonTraceSession.hpp:71) plus GetNumOverflowedPresents (PresentMonTraceConsumer.hpp:382). Any loss makes the run invalid.
- Thread policy for both threads: apply_thread_policy(ThreadPolicy{.efficiency_class = vi::runtime::system_topology().efficiency_class().efficiency_class, .qos = vi::runtime::QosLevel::Default}).
  - Topology::efficiency_class() returns a CoreClass (topology.h:94), and ThreadPolicy::efficiency_class is std::optional<uint8_t> (thread_policy.h:73).
  - Never EcoQoS (risk of buffer loss) and never TIME_CRITICAL.
  - Code comment: LP-E cores have no L3, so the consumer does not evict the game's 12 MB P-core L3.
- The library installs no SetConsoleCtrlHandler or atexit hook; executables own signal handling.
- ERROR_ACCESS_DENIED maps to Error{code, 'real-time ETW needs Performance Log Users or elevation', owner_action}.

(5) CLI: vi_capture (src/capture/tool/main.cpp)
- vi_capture (--pid N | --process-name X.exe | --etl FILE) [--timed S] [--out frames.csv] [--summary s.json] [--no-gpu] [--session-name N] [--privilege] [--stop-stale]
- Its console handler calls stop(). --process-name polls Toolhelp32 every 250 ms.
- The CSV is PresentMon-compatible.
- summary.json:
  - vi::stats over app cadence (MsBetweenAppStart, falling back to MsBetweenPresents) and over display cadence, with tail-sufficiency flags;
  - dropped %, latency p50/p99, MsCPUBusy and MsGPUBusy medians, FrameType counts;
  - health, privilege and the PresentMon commit.

(6) Tests: tests/unit/capture (LABELS unit capture)
- test_capture_gold_etl:
  - Replay Tests/Gold/test_case_0..5.etl offline.
  - CaptureConfig is derived from each gold header exactly as Tests/PresentMon.cpp:250-288 does:
    - track_gpu_video iff MsVideoBusy is present;
    - track_input iff the click/all-input latency columns are present;
    - track_frame_type iff FrameType is present;
    - track_app_timing iff MsInstrumentedLatency is present;
    - track_pc_latency iff MsPCLatency is present.
  - Compare by column name with vi::csv: equal row counts in order, numeric |delta| <= 1e-4, NA equals NaN, strings exact.
  - The compared columns are the gold header intersected with our mapping, and the test prints them. Any exclusion must be on an in-test list with a reason; the target is an empty list.
- test_capture_privilege: the report is internally consistent (None iff neither elevated nor a member), and owner_action is non-empty when the level is None.
- test_capture_shims: pmlog chains compile and emit nothing; Except<T> can be thrown and caught.
- test_capture_stale_sessions: name and liveness filtering over an injected session list. No real sessions are touched.
- test_capture_live (LABELS privileged): exits 77 when the level is None. Otherwise a 120-frame flip-model swap chain in our own process gives at least 100 records and health.valid().

MUST-RUN (W1): test_capture_gold_etl, test_capture_privilege, test_capture_shims, test_capture_stale_sessions.
MUST-RUN after OA-4: test_capture_live.

### `procctl` — Track A, wave 1

- **Owned paths:** src/procctl/**; tests/unit/procctl/**
- **Depends on:** p1_scaffold
- **Privileges:** None for our own children and the stand-in. Whether PowerSetUserConfigured*PowerMode needs elevation on build 26340 is UNVERIFIED; it is opt-in, and its set/restore test runs only with VI_TEST_ALLOW_POWER_MODE=1. procctl never self-elevates, never enables SeDebugPrivilege, and refuses to launch anything from an elevated token.
- **Estimated size:** 2600 lines

**Spec.**

PRINCIPLE
Change everything except the game. Touch the game only with rights that an anti-cheat ObRegisterCallbacks filter cannot strip: Microsoft's OB_PRE_CREATE_HANDLE_INFORMATION docs list PROCESS_SET_INFORMATION as strippable, but not SET_LIMITED or QUERY_LIMITED. Always read back what was applied.

API: vi/procctl/procctl.h, namespace vi::procctl
- Tier {T0_NoHandle, T1_QueryLimited, T2_SetLimited, T3_SetInformation} and access_mask(Tier):
  - T1 = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE
  - T2 = T1 | PROCESS_SET_LIMITED_INFORMATION
  - T3 = T2 | PROCESS_SET_INFORMATION
  - static_assert that no tier includes VM_READ, VM_WRITE, VM_OPERATION, CREATE_THREAD, DUP_HANDLE or SUSPEND_RESUME.
- ProcessIdentity {pid, image_name, image_path, create_time}: create_time comes from GetProcessTimes through a T1 handle.
- snapshot_processes(): Toolhelp32 plus QueryFullProcessImageNameW via T1.
- ancestors(identity): the th32ParentProcessID chain. A parent is accepted only if its create_time is earlier than the child's.
- wait_for_process(Matcher, timeout, poll_ms=100, stop_token).
- query_state: a T1 handle is opened, used and closed immediately.
- KnobRequest:
  - CpuSetChoice: unset | p_only | e_only | all | explicit_ids, with IDs taken from topology classes;
  - PriorityChoice: normal | above_normal | high. REALTIME cannot be represented, and high requires explicit_high;
  - QosChoice: system | high | eco;
  - TimerResolutionPolicy.
- KnobResult apply(identity, request, ApplyPolicy{max_tier, anti_cheat}):
  - anti_cheat caps the tier at T2 and allows exactly one attempt; ACCESS_DENIED is logged, never retried;
  - records requested, achieved, error and tier_used per knob;
  - re-checks create_time before every handle open.

PowerModeGuard (OPT-IN; vi_tune default OFF)
- describe() for the dry-run.
- Save with PowerGetUserConfiguredACPowerMode/DC (powrprof.h:445).
- Write an UndoJournal record of kind 'power_mode' BEFORE setting.
- Set with PowerSetUserConfiguredACPowerMode/DC (powrprof.h:455) to BEST_PERFORMANCE, NONE or BEST_EFFICIENCY (winnt.h:17828-17862).
- Restore in the destructor and through the journal restorer. Watch EFFECTIVE_POWER_MODE_V2 notifications.
- Never call PowerSetActiveOverlayScheme.

BackgroundShaper (OPT-IN, default OFF)
- plan(target, cfg) returns a ShapePlan {pid, image, create_time, before, intended} with no side effects; then apply(plan) and restore().
- Candidates: same token user (OpenProcessToken + TokenUser) and same session.
- Exclusions:
  - system, shell and input: System, smss, csrss, wininit, winlogon, services, lsass, dwm, audiodg, fontdrvhost, explorer, sihost, ctfmon, TextInputHost, ShellExperienceHost, StartMenuExperienceHost, conhost, OpenConsole, WindowsTerminal;
  - anti-cheat: BEService*, EasyAntiCheat*, start_protected_game.exe;
  - PresentMon*, vi_*, and vi_tune's own process tree and console host;
  - the target, its descendants AND its ancestors (the launcher chain);
  - the manifest's launcher_images (for example steam.exe and steamwebhelper.exe; title launchers come from learn mode);
  - any process that returns ACCESS_DENIED.
- Changes: EcoQoS (ControlMask=StateMask=EXECUTION_SPEED), default CPU sets to the efficiency class, and optionally BELOW_NORMAL priority and MEMORY_PRIORITY_LOW.
- Write an UndoJournal record of kind 'process_state', keyed by pid and create_time, BEFORE changing anything.
- restore() skips processes that exited or whose PID was reused.
- Code comment: this frees the shared 17-37 W budget and the 12 MB L3, which only the P-cores can use.

launch_direct(exe, args, cwd, pre_resume knobs, LaunchPolicy): only for manifests with kernel anti-cheat false.
- A job object with only JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, attached via PROC_THREAD_ATTRIBUTE_JOB_LIST.
- CREATE_SUSPENDED|EXTENDED_STARTUPINFO_PRESENT; apply the knobs; ResumeThread.
- DuplicateHandle down to the T1 mask, then close the full-access handles.
- Returns {identity, T1 handle, job}.

launch_uri(uri, LaunchPolicy): ShellExecuteExW with SEE_MASK_NOASYNC and no process handle.

ELEVATION
- Both launch functions refuse when the caller's token is elevated (TokenElevation), unless allow_elevated_launch is set. vi_tune never sets it.
- Reason: an elevated ShellExecuteExW of a store URI would start the platform, and therefore the game, elevated.

ExitWatcher
- For anti-cheat targets: poll Toolhelp every 250 ms and compare create_time. No handle is ever held for the whole run, because BattlEye and EAC observe even limited handles (research).
- Non-anti-cheat targets may wait on their T1 handle.

Other functions
- query_game_mode: GetSystemCpuSetInformation with a T1 handle (Allocated / AllocatedToTargetProcess), plus whether the effective mode is GameMode.
- foreground_pid: GetForegroundWindow + GetWindowThreadProcessId.
- request_close: PostMessageW(WM_CLOSE) to the target's top-level windows. TerminateProcess is never used on anti-cheat titles.

NEVER
- Thread handles to game threads, job objects on protected titles, hard affinity, IFEO PerfOptions, undocumented registry keys, or D3DKMTSetProcessSchedulingPriorityClass.

TESTS: tests/unit/procctl
Helper exe vi_procctl_child. On each stdin line it prints JSON with: GetProcessDefaultCpuSets, GetPriorityClass, ProcessPowerThrottling, memory priority, GetThreadSelectedCpuSets of its initial thread, and the processor numbers (GetCurrentProcessorNumberEx) sampled on the initial thread and on a thread it creates on command. The command 'crash' calls TerminateProcess(GetCurrentProcess(), 3). It exits on EOF.
- test_procctl_tiers: the forbidden-bit check holds; SetPriorityClass on a T1 handle fails with ERROR_ACCESS_DENIED.
- test_procctl_apply_external: every knob applied through T2/T3 equals the child's self-report and the achieved record; after restore the original state is back.
- test_procctl_launch_direct:
  - pre-resume knobs appear in the child's first report;
  - the returned handle is T1 only (SetPriorityClass gives ACCESS_DENIED);
  - closing the job kills the child;
  - a thread created after SetProcessDefaultCpuSets reports processors only inside the set (asserted);
  - the initial thread's samples are printed as research evidence, not asserted.
- test_procctl_shaper: allow-list mode, so only test-spawned children are shaped; the dry-run plan equals the applied changes; restore gives back the originals; an ancestor of the target never appears in the plan.
- test_procctl_power_mode_readonly: the get call succeeds or reports a win32 error. Set/restore runs only with VI_TEST_ALLOW_POWER_MODE=1.
- test_procctl_journal_recovery:
  - an injected fake PowerApi; the child records, applies, then calls TerminateProcess on itself, so neither destructors nor atexit handlers run (std::exit would run them and prove nothing);
  - restore_all() restores the fake state; a torn last line is ignored.
- test_procctl_pid_reuse_guard: a stale create_time is refused.
- test_procctl_elevation_policy: an injected elevated-token probe makes the launch refuse.
- test_procctl_exit_watcher: the child's exit is detected without an open handle.

MUST-RUN (W1): all of the above, except the power-mode set path.

### `telemetry` — Track A, wave 1

- **Owned paths:** src/telemetry/** (incl. src/telemetry/tool/**); tests/unit/telemetry/**
- **Depends on:** p1_scaffold, vendor_intake
- **Privileges:** None. Every source was verified unelevated on this machine: EMI, IGCL getters, PDH, the battery IOCTL, CallNtPowerInformation and D3DKMT queries.
- **Estimated size:** 3000 lines
- **External inputs:**
  - igcl_api.h from the promoted PresentMon at IntelPresentMon/ControlLib/igcl/ (Intel licence, header only, never committed). Without it, IgclSource compiles out.
  - The driver-installed C:/Windows/System32/ControlLib.dll 1.2.291.0 (present; Authenticode valid according to the research)

**Spec.**

API: vi/telemetry/telemetry.h, namespace vi::telemetry
- SourceKind {Emi, Igcl, Pdh, Battery, PowerMode}.
- SourceInfo {kind, available, reason, version, channels, hz}.
- RawSample {qpc, source_time_s, kind, values}: values are raw cumulative counters or gauges.
- PowerEvent.
- SamplerConfig {emi=true, emi_hz=100, igcl=true, igcl_hz=20, pdh=true, pdh_hz=10, battery=true, battery_hz=1, optional target_pid, place_on_efficiency_class=true}.
- Sampler {start() returning vector<SourceInfo>; set_target_pid; stop(); snapshot()}.
- TelemetryLog {sources, samples, power_events, qpc_freq; write_jsonl; static read_jsonl}.
- WindowSummary summarize(log, qpc_b, qpc_e, topology). Fields:
  - energy_j, avg_w and p95_w for pkg, pp0, pp1, dram and igcl_gpu;
  - gpu, render and media busy %;
  - GPU clock avg/p5/p95, with actual vs tdp vs request;
  - power_limited_frac and tdp_below_request_frac;
  - CPU effective MHz per class, min perf limit %, min passive limit %;
  - target 3D utilisation and target shared bytes;
  - ac_online, battery_w, power_mode_changes, valid and invalid_reasons;
  - a note gpu_energy_sources_disagree (RAPL PP1 vs IGCL), kept until the campaign cross-validates them.
- joules_per_frame uses PKG.
- Energy is integrated exactly from the cumulative counters, linearly interpolated at the window edges, on the same QPC timebase as PresentMon.

ENVIRONMENT: vi/telemetry/environment.h (read-only, unelevated)
- EnvironmentFingerprint query_environment(LUID):
  - HAGS: D3DKMTOpenAdapterFromLuid (d3dkmthk.h:6356) and D3DKMTQueryAdapterInfo (:6292) with KMTQAITYPE_WDDM_2_7_CAPS = 70 (:2692), reading D3DKMT_WDDM_2_7_CAPS.HwSchEnabled and HwSchEnabledByDefault (d3dkmdt.h:2130-2138), then D3DKMTCloseAdapter.
  - Adapter description, LUID and UMD version (IDXGIAdapter::CheckInterfaceSupport).
  - OS build: RtlGetVersion through GetProcAddress, falling back to the read-only registry values CurrentBuildNumber and UBR, labelled as such.
  - AC state and battery charging state.
  - Display refresh from EnumDisplaySettingsW. NEVER DwmGetCompositionTimingInfo: hardware_profile.json:2358-2361 shows a 60 Hz mode but 100 Hz DWM timing.
  - Background-noise heuristics: WSL VM process present (image names vmmem/vmmemWSL are UNVERIFIED, so the result is reported as a heuristic) and MsMpEng.exe CPU-time delta over 2 s.
- ForeignCpuSampler: CPU seconds at window begin and end for every process except an exclusion set (the target and anti-cheat images), via PROCESS_QUERY_LIMITED_INFORMATION and GetProcessTimes. Processes that deny access are counted as unknown.

SOURCES
(1) EmiSource
- Enumerate: SetupDiGetClassDevsW(&GUID_DEVICE_ENERGY_METER, ..., DIGCF_PRESENT|DIGCF_DEVICEINTERFACE), SetupDiEnumDeviceInterfaces, SetupDiGetDeviceInterfaceDetailW.
- Open: CreateFileW(GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE).
- Discover: IOCTL_EMI_GET_VERSION (require EMI_VERSION_V2), IOCTL_EMI_GET_METADATA_SIZE, IOCTL_EMI_GET_METADATA. Walk the channels with EMI_CHANNEL_V2_NEXT_CHANNEL and require EmiMeasurementUnitPicowattHours.
- Select channels by NAME: RAPL_Package0_PKG, PP0, PP1, DRAM.
- Sample with IOCTL_EMI_GET_MEASUREMENT. W = dE x 3.6e-9 / (dT x 1e-7).
- 100 Hz in bench mode, 10 Hz in monitor mode.

(2) IgclSource
- Our own loader: LoadLibraryExW(L"ControlLib.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) only. The upstream wrapper's _DEBUG path adds the application directory, which is a DLL-planting risk.
- GetProcAddress for ctlInit, ctlClose, ctlEnumerateDevices, ctlGetDeviceProperties, ctlPowerTelemetryGet, ctlEnumFrequencyDomains, ctlFrequencyGetProperties, ctlFrequencyGetState, ctlEnumEngineGroups, ctlEngineGetProperties, ctlEngineGetActivity, ctlEnumTemperatureSensors and ctlEnumPowerDomains.
- Never bind ctlPowerTelemetryGetV2: ControlLib 1.2.291.0 does not export it (measured).
- Run the mixed-runtime guard first: SetupDiOpenDevRegKey(DIREG_DRV) to read ControlApiPath, then GetFileVersionInfoW (mirrors IgclControlLibCompatibility.cpp:140-258).
- ctlInit{Size, AppVersion=CTL_MAKE_VERSION(1,1), flags=CTL_INIT_FLAG_USE_LEVEL_ZERO}.
- ctl_power_telemetry_t{Size, Version=1}: read telemetry items only when bSupported && type==CTL_DATA_TYPE_DOUBLE: timeStamp, gpuEnergyCounter, gpuCurrentClockFrequency, and the global, renderCompute and media activity counters.
- The five gpu*Limited fields are plain bool with no support bit (igcl_api.h:6731-6745):
  - record them as tri-state: true, or false_or_unsupported;
  - a 'limited' verdict needs corroboration from ctlFrequencyGetState throttleReasons, or tdp < request.
- Also ctlFrequencyGetState for the GPU and MEDIA domains, and ctlEngineGetActivity for GT, RENDER and MEDIA.
- Own thread at 20 Hz, because the measured p99 call latency is about 26 ms.
- static_assert the struct sizes, and record the ControlLib version and sizeof in SourceInfo.version.
- When igcl_api.h is absent, VI_TELEMETRY_HAVE_IGCL=0 and the source reports unavailable.

(3) PdhSource
- PdhOpenQueryW and PdhAddEnglishCounterW for:
  - Processor Information(*): % Processor Performance, Processor Frequency, % Processor Utility, % Performance Limit, Performance Limit Flags, Parking Status;
  - GPU Engine(*)\Utilization Percentage;
  - GPU Process Memory(*): Shared Usage and Local Usage;
  - GPU Adapter Memory(*)\Shared Usage;
  - Thermal Zone Information(*): % Passive Limit and Throttle Reasons.
- One priming collect, then PdhGetFormattedCounterArrayW(PDH_FMT_DOUBLE).
- GPU Engine instance parser for pid_<P>_luid_0x<H>_0x<L>_phys_<n>_eng_<n>_engtype_<T>. Filter by the target pid and by the LUID from IDXGIFactory6::EnumAdapterByGpuPreference(HIGH_PERFORMANCE). Never hard-code a LUID.
- GPU utilisation follows the Task Manager convention: the busiest engine.
- CPU effective MHz = Processor Frequency x % Processor Performance / 100, split by vi::runtime classes.
- Performance Limit Flags bit meanings are UNVERIFIED, so the raw value is stored.
- 10 Hz.

(4) BatterySource
- GetSystemPowerStatus plus CallNtPowerInformation(SystemBatteryState), with Rate as a signed LONG in mW. 1 Hz.

(5) PowerModeSource
- PowerRegisterForEffectivePowerModeNotifications(EFFECTIVE_POWER_MODE_V2) plus AC/DC changes, with an initial snapshot from vi::runtime::probe_power().
- Any event inside a window marks it invalid.

TEMPERATURE
- Deliberately absent: IGCL reports 0 sensors, the ACPI zone reads 0 K, D3DKMT perf data is all zeros, and WinRing0 is banned. Throttle proxies only.

THREADS
- One thread per source: apply_thread_policy(ThreadPolicy{.efficiency_class = vi::runtime::system_topology().efficiency_class().efficiency_class, .qos = vi::runtime::QosLevel::Eco}).
- Pacing: PreciseSleeper::sleep_until_qpc(deadline, 0), so there is no spinning.
- All rates come from source timestamps.

CLI: vi_telemetry_probe
- --list-sources | --env | --seconds N [--pid P] [--out log.jsonl] [--summary s.json] [--no-emi|--no-igcl|--no-pdh|--no-battery]

TESTS: tests/unit/telemetry
- test_telemetry_emi_parse: a synthetic 4-channel buffer parses; truncated buffers are rejected with no out-of-bounds reads.
- test_telemetry_emi_live: exits 77 only if there is no EMI device. At least 2 samples; energy non-decreasing; time strictly increasing; the 4 RAPL channels found by name.
- test_telemetry_igcl_live: exits 77 only if ControlLib.dll is absent or IGCL is compiled out. ctlInit succeeds; 3 samples with strictly increasing timeStamp and non-decreasing energy; the bSupported set is reported, not asserted.
- test_telemetry_pdh_parse.
- test_telemetry_summarize: synthetic ramps give exact J and W (relative error <= 1e-12); edge interpolation is exact; a power event gives invalid with its reason.
- test_telemetry_jsonl_roundtrip.
- test_telemetry_battery_sign.
- test_telemetry_environment: the HAGS query gives a bool or a recorded NTSTATUS; refresh equals the EnumDisplaySettingsW mode.
- test_telemetry_flags_tristate: false without corroboration becomes false_or_unsupported.

MUST-RUN (W1): all of the above, except test_telemetry_igcl_live, which is must-run under gate OA-1.

### `b2_decoder` — Track B, wave 2

- **Owned paths:** src/gpu_xlat/CMakeLists.txt; src/gpu_xlat/include/vi/gpu_xlat/{isa.h,decoder.h,code_object.h,msgpack.h}; src/gpu_xlat/decoder/**; src/gpu_xlat/code_object/**; tools/gen_rdna2_tables.py; tests/unit/gpu_xlat/CMakeLists.txt; tests/unit/gpu_xlat/gpu_xlat_test_util.h; tests/unit/gpu_xlat/test_decoder_*.cpp; tests/unit/gpu_xlat/test_code_object_*.cpp; tests/unit/gpu_xlat/isa_oracle/**; tests/unit/gpu_xlat/llvm_mnemonic_aliases.json; tests/python/test_gen_rdna2_tables.py
- **Depends on:** p1_scaffold, vendor_intake, b2_corpus
- **Privileges:** None.
- **Estimated size:** 2500 lines
- **External inputs:**
  - OA-3: third_party/amd_isa_xml with the RDNA2 XML. The generator finds it by its <Architecture> name. If OA-3 is unmet, b2_decoder and the components that depend on it move to the next wave.
  - The promoted third_party/GPUOpen-Tools__isa_spec_manager, used only as a test oracle

**Spec.**

CMAKE CONVENTIONS (owned here; later B2 components reuse them without editing)
- vi_gpu_xlat: STATIC from file(GLOB CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*/*.cpp), excluding tool/.
- if(EXISTS tool/CMakeLists.txt) add_subdirectory(tool).
- Links vi_core and vi_runtime. Links vi_gpu and vi::dxc when those targets exist, defining VI_GPU_XLAT_HAVE_GPU and VI_GPU_XLAT_HAVE_DXC.
- Reads vi_recomp's elf_types.h layouts read-only; vi_recomp is never edited.
- tests/unit/gpu_xlat/CMakeLists.txt: foreach test_*.cpp, vi_add_test(LIBS vi_gpu_xlat LABELS unit gpu_xlat DEFINITIONS VI_GPU_CORPUS_DIR="${CMAKE_SOURCE_DIR}/tests/gpu_corpus"). Names starting test_gpu_ also get AGILITY, RUN_SERIAL and label gpu.

(1) Table generator: tools/gen_rdna2_tables.py (python -I, stdlib xml.etree)
- Refuse <!DOCTYPE and <!ENTITY, checked on the raw bytes before parsing.
- The XML's sha256 must equal the member hash recorded in config/deps.lock.json.
- Parse the schema in isa_spec_manager documentation/spec_documentation.md:
  - Encodings: masks, identifiers, conditions, Order, bit layouts.
  - Instructions: name, flags, encodings, opcode, and operands (field, data format, type, size, input/output, implicit).
  - OperandTypes: predefined values such as inline constants and special registers.
- Emit a deterministic rdna2_isa_tables.inc into the BUILD dir, with a header carrying the source sha256 and the <License> text.
- If the XML is absent, VI_GPU_XLAT_HAVE_ISA_TABLES=0 and the decoder returns 'ISA tables unavailable: run tools/fetch_deps.py'.
- The tables are never committed until the owner has confirmed the licence.

(2) Decoder API: vi/gpu_xlat/decoder.h
- OperandKind {Sgpr, Vgpr, Special, InlineConst, Literal, Imm, Label}.
- Operand {kind, index, dwords, imm, input, output, mods}.
- Instruction {pc, size, encoding, opcode, op_id, name, ops[8], nops, flags}.
- decode_one and decode_stream. They never throw or crash; an invalid word gives an error carrying its pc.
- format() produces llvm-objdump-like syntax.
- Encodings are matched in XML Order priority. The literal dword is consumed when the operand is the literal-constant code.

(3) Code-object parser: vi/gpu_xlat/code_object.h
- Bounds-checked ELF64 with e_machine 224. Accepts ET_DYN and ET_REL.
- 64-byte kernel descriptor:
  - offsets 0 GROUP_SEGMENT_FIXED_SIZE, 4 PRIVATE_SEGMENT_FIXED_SIZE, 8 KERNARG_SIZE, 16 KERNEL_CODE_ENTRY_BYTE_OFFSET, 44 RSRC3, 48 RSRC1, 52 RSRC2;
  - enable_sgpr bits 448-454 and ENABLE_WAVEFRONT_SIZE32 bit 458 (AMDGPUUsage.rst@llvmorg-23.1.7:6010-6206);
  - FLOAT_DENORM_MODE_32 from RSRC1.
- The entry comes from the STT_FUNC symbol, cross-checked against the descriptor for ET_DYN.
- NT_AMDGPU_METADATA (note type 32) is read with msgpack.h (depth limit 32).

(4) Oracle: tests/unit/gpu_xlat/isa_oracle
- A test-only STATIC library built from third_party/GPUOpen-Tools__isa_spec_manager/source/isa_decoder plus its bundled tinyxml2.
- C++17 (its CMakeLists.txt:11), /W3, no vi_build_flags.
- Built only when both that tree and the XML exist. Header: include/amdisa/isa_decoder.h.

TESTS
- test_decoder_corpus:
  - PRIMARY (structural): for every corpus kernel, decoded boundaries, sizes, encoding and opcode match the addresses and bytes in out/<k>.s.
  - SECONDARY (text): mnemonics are equal after mapping through llvm_mnemonic_aliases.json, a reviewed table for LLVM's _e32/_e64/_dpp/_sdwa suffixes and naming differences from the AMD XML. Every entry has a reason. Operand text is equal after normalisation. Any unmapped difference fails.
- test_decoder_oracle: exits 77 only if isa_spec_manager is absent. IsaDecoder names equal ours for the whole stream.
- test_decoder_fuzz: 100000 seeded random words; no crash; size <= remaining bytes.
- test_code_object_corpus: descriptor and metadata match llvm-readobj (kernarg size, group segment, wavefront_size 32, sgpr/vgpr counts), and args equal the manifest.
- test_code_object_malformed: truncated headers, bad e_machine, section-table overflow, note overflow and msgpack depth bombs are rejected with an offset.
- tests/python/test_gen_rdna2_tables.py: DOCTYPE/ENTITY rejected; a synthetic XML gives the golden .inc; output is deterministic.

MUST-RUN (W2, under gate OA-3): test_decoder_corpus, test_decoder_oracle, test_decoder_fuzz, test_code_object_corpus, test_code_object_malformed, python_tools.

### `hw_probe_p1` — Track shared, wave 2

- **Owned paths:** tools/hw_probe/** (main.cpp, CMakeLists.txt, host_inventory.py, render_profile.py, shaders/** new); tests/python/test_hw_probe_phase1.py
- **Depends on:** p1_scaffold, capture, telemetry, procctl
- **Privileges:** None. It only reports privilege state; it never starts an ETW session.
- **Estimated size:** 700 lines

**Spec.**

Extends the Phase 0 probe so later decisions rest on measured facts. tools/hw_probe/CMakeLists.txt was moved verbatim by p1_scaffold in wave 0.

(1) hw_probe --only phase1 [--out path]
The default output stays config/hardware_profile.json; tests always pass --out. It adds a 'phase1' object:
- capture: vi::capture::probe_capture_privilege().
- telemetry: the Sampler source list and vi::telemetry::query_environment() (HAGS, UMD version, refresh from the display mode, OS build).
- procctl: read-back of the current process's knobs, and a summary of GetSystemCpuSetInformation Allocated flags.
- d3d12_wave: two cs_6_6 shaders built through vi_compile_hlsl.
  - wave_lanes_cs has no attribute; wave32_cs has [WaveSize(32)].
  - Each writes WaveGetLaneCount() per lane to a UAV.
  - Records the PSO HRESULT and the observed lane counts. WaveLaneCountMin/Max are 16/32 (hardware_profile.json:1066-1067), so this shows whether [WaveSize(32)] is accepted and honoured.
- groupshared: echoes the caps variable_groupshared_limits.
  - If MaxGroupSharedMemoryPerGroupCS > 32768 and SM 6.10 is reported, a cs_6_10 shader with [GroupSharedLimit(65536)] (microsoft hlsl-specs proposals/0049-variable-groupshared-memory.md:11,53) round-trips 64 KiB.
  - UNVERIFIED until it runs.
- float_probes: f32 denormal behaviour under -denorm preserve vs ftz, and f16 NaN propagation (a research B2 open question). Recorded as observations.

(2) Links vi_capture, vi_telemetry and vi_procctl when those targets exist; otherwise each section reports 'component absent'.

(3) render_profile.py renders the phase1 section into docs/HARDWARE_PROFILE.md. host_inventory.py only reads the new keys.

(4) Tests
- hw_probe_phase1_smoke: add_test in tools/hw_probe/CMakeLists.txt running hw_probe --only phase1 --no-bench --out <bin>/phase1.json. Exit code 0 and every key present. LABELS gpu, RUN_SERIAL.
- tests/python/test_hw_probe_phase1.py: render_profile.py renders a synthetic phase1 fixture deterministically and validates the schema keys.

The committed hardware profile is regenerated only in wave 5, on a quiet machine.

MUST-RUN (W2): hw_probe_phase1_smoke, python_tools.

### `refrender_core` — Track B, wave 2

- **Owned paths:** src/refrender/** EXCEPT src/refrender/features/{xess_*,xell_*,xefg_*,dstorage_*}.{h,cpp}; tests/unit/refrender/** EXCEPT tests/unit/refrender/test_feat_*.cpp
- **Depends on:** p1_scaffold, vendor_intake
- **Privileges:** None. Window tests need the interactive desktop and exit 77 without one.
- **Estimated size:** 4300 lines
- **External inputs:**
  - Optional: Provider/PresentMonProvider.{h,cpp} from the promoted PresentMon (MIT). Markers compile out if it is absent.
  - Recommended: OA-5 (Graphics Tools) so the debug layer and GPU-based validation can validate barriers

**Spec.**

ROLE
The Track B3 reference renderer, and the vi_tune stand-in and ground-truth oracle.

TARGETS (src/refrender/CMakeLists.txt; return() if vi_gpu, vi_gpu_ext or vi_runtime is missing)
- vi_refrender: STATIC.
- vi_refrender_features: OBJECT from file(GLOB CONFIGURE_DEPENDS features/*.cpp). Static-library registrar objects would be dropped by the linker.
  - PRE-WIRED here for the wave 3 feature files, so refrender_features never edits this file: SYSTEM include dirs of vi::xess and vi::directstorage when those targets exist (same pattern as src/gpu_ext/CMakeLists.txt:22-37), with VI_REFRENDER_HAVE_XESS and VI_REFRENDER_HAVE_DSTORAGE; also links vi_gpu_ext (dstorage_test_pattern_fill, dstorage_probe.h:38) and vi::dxc.
- vi_pm_provider: OBJECT from third_party/GameTechDev__PresentMon/Provider/PresentMonProvider.cpp (MIT; includes only windows.h, evntrace.h and evntprov.h, :8-16). /W0, no vi_build_flags, defines VI_REFRENDER_HAVE_PM_PROVIDER.
- refrender.exe: app/main.cpp with VI_D3D12_AGILITY_SDK_EXPORTS() exactly once, plus vi_gpu_ext_deploy.
- tests/unit/refrender/CMakeLists.txt: foreach test_*.cpp, vi_add_test(LIBS vi_refrender vi_refrender_features [vi_pm_provider] LABELS gpu refrender AGILITY), with RUN_SERIAL for names containing 'window' or 'feat'.

REUSE (no duplication)
- vi::gpu: Device::create, CommandQueue, CommandContext, UmaAllocator, FrameRing, PsoCache, create_root_signature, transition, readback_buffer.
- vi::runtime: system_topology, apply_thread_policy, JobSystem, precise_sleep_until_qpc, and the process-knob getters.
- vi::stats, vi::csv, vi::json, vi::fs::data_dir.
- Shaders through vi_compile_hlsl, SM 6.6 floor:
  - scene_vs: procedural geometry from SV_VertexID/SV_InstanceID;
  - scene_ps: Lambert shading plus a shading_iterations noise loop; writes colour and R16G16_FLOAT motion vectors;
  - particles_cs, upscale_native_cs, tonemap_ps, digits_ps.

FRAME MODEL
- Output is the swap-chain size: 1920x1200 borderless by default (Decision E). The internal extent comes from render_scale or from the IUpscaler. A Halton(2,3) jitter is applied only when requested.
- Per-frame instance data (64 B each) and constants live in FrameRing on the GPU upload heap. Code comment: CacheCoherentUMA=FALSE, so these are write-combined pages; write sequentially, never read back.
- Barriers default to enhanced barriers through ID3D12GraphicsCommandList7::Barrier (EnhancedBarriersSupported TRUE, hardware_profile.json:1143). barriers=legacy uses vi::gpu::transition.
- CPU simulation is deterministic by frame index (t = frame_index / path_frames): cpu_workers JobSystem jobs, each doing cpu_sim_iterations.
- Frame cap via precise_sleep_until_qpc(deadline, 0). No busy-waiting, because CPU and GPU share one power budget.

FIXED-WORK BENCHMARK
- --bench-frames N, or --bench-loops L meaning L x path_frames, after --warmup-frames W.
- --max-seconds S is only a safety timeout (exit_reason 'timeout').
- Every configuration therefore renders the same content. summary.json records frames, loops covered and elapsed time.

PSO CACHE KNOB: pso_cache=on|off|cold
- cold deletes the app PSO library AND compiles scene_ps at startup through IDxcCompiler3 (vi::dxc) from embedded HLSL with -D VI_SALT=<random u32>, used in a branch the compiler cannot fold. The DXIL hash is then new and the driver and OS caches miss.
- Deleting only the app library would leave those caches warm. ID3D12Device9::ShaderCacheControl needs Developer Mode, which is off on this machine.

PRESENT (IPresentPath 'dxgi')
- CreateSwapChainForHwnd with FLIP_DISCARD, 3 buffers, FRAME_LATENCY_WAITABLE_OBJECT, SetMaximumFrameLatency, and ALLOW_TEARING only when vsync=0 and it is supported. Same rules as frame_pacing.cpp:262-300.
- Tests use SW_SHOWNOACTIVATE; bench mode activates the window.

GROUND TRUTH: frames_inproc.csv, one row per frame
- Columns: frame_id, qpc_frame_start, qpc_sim_begin/end, qpc_submit_begin/end, qpc_present_begin/end, gpu_begin_qpc, gpu_end_qpc, dxgi_present_count, dxgi_present_refresh_count, dxgi_sync_refresh_count, dxgi_sync_qpc, dxgi_stats_hr, last_present_count, fg_frames_presented, xell_*, upscaler, pso_misses.
- GPU timestamps (D3D12_QUERY_TYPE_TIMESTAMP) are mapped to QPC with GetTimestampFrequency and GetClockCalibration (d3d12.h:9390/9393), recalibrated every 600 frames with both samples logged.
- GetFrameStatistics failures are logged by HRESULT; DXGI_ERROR_FRAME_STATISTICS_DISJOINT has been seen in the hardware profile.
- The refresh period never comes from DWM.

INTEL-PRESENTMON MARKERS (setting pm_markers=on|off, when the provider is compiled)
- PresentMonProvider_Initialize and PresentMonProvider_ShutDown (PresentMonProvider.h:21-23).
- Per frame: Application_SimulationStart/End, RenderSubmitStart/End and PresentStart/End (:135-150), plus PresentMonProvider_PresentFrameType(..., PresentMonProvider_FrameType_Original) (:67-78), all with frameId = frame_id.

SETTINGS (the 'game settings file' that vi_tune edits)
- JSON schema v1 at {data_dir}/refrender/settings.json, overridable with --settings. Duplicate keys are rejected; an unknown key exits 4.
- Keys (range, default):
  - render_scale 0.25-1.0, default 1.0
  - output_mode windowed|borderless, default borderless; width and height, 0 meaning monitor size
  - vsync 0|1, default 1; max_frame_latency 1-3, default 1; frame_cap_hz 0-240, default 0
  - object_count 1-200000, default 20000; shading_iterations 0-512, default 32; particle_count 0-4194304, default 262144
  - cpu_workers 0-8, default 3; cpu_sim_iterations 0-1000000, default 2000; path_frames 600-36000, default 1800
  - upscaler, default native; xess_quality, default balanced; frame_gen, default off; xell, default off
  - streaming, default off; stream_mb_per_s 0-2000
  - pso_cache on|off|cold, default on; barriers enhanced|legacy, default enhanced; pm_markers, default on
  - self_cpu_sets none|p|e|all; self_qos default|high|eco; self_priority normal|above_normal|high
  - seed, default 1
- Feature-backed values are validated against the registry.
- --dump-settings-schema prints {schema_version, keys:[{name, type, range|enum, default, feature_backed, values:[{name, available, reason}]}]}. This is the runtime contract vi_tune uses, so there is no build-time coupling to feature names.

CLI
- refrender [--settings P] [--set k=v]... [--bench-frames N | --bench-loops L] [--warmup-frames W] [--max-seconds S] [--out DIR] [--headless N --headless-size WxH --headless-out F] [--dump-settings-schema]
- Exit codes: 0 ok; 3 device removed (logs GetDeviceRemovedReason); 4 settings invalid; 5 feature unavailable (lists the registered names).
- summary.json:
  - settings echo plus sha256; adapter and UMD version; RuntimeInfo;
  - validation_layer {available, gbv}. It is unavailable today (DXGI_ERROR_SDK_COMPONENT_MISSING), so barrier correctness is UNVERIFIED until OA-5;
  - app-cadence stats after warmup; GPU time stats; DXGI display-interval stats; PSO stats;
  - the self-policy as achieved, read back through vi_runtime getters;
  - frames, loops and exit_reason.

FEATURE SEAMS: vi/refrender/feature.h
- IUpscaler, IPresentPath, ILatencyHook, IStreamer.
- register_feature(kind, name, factory) plus a static Registrar.
- Native implementations: native_upscaler, dxgi_present, null_latency, null_streamer.

TESTS
- test_refrender_settings.
- test_refrender_schema_dump: every key appears with its default, and the native feature values are present.
- test_refrender_headless_determinism: 64 frames at 320x200, run twice, give the same readback sha256. The corner pixel equals the clear colour. Enhanced and legacy barriers give identical bytes.
- test_refrender_timestamps: over 120 frames, begin < end for every frame, GPU intervals do not overlap in submission order, and GPU begin >= qpc_submit_begin.
- test_refrender_window_smoke: 120 frames give 120 rows with strictly increasing qpc_present_begin, and summary.json has every key.
- test_refrender_job_determinism: cpu_workers 0..4 give identical instance hashes.
- test_refrender_feature_registry.
- test_refrender_fixed_work: --bench-frames 300 gives exactly 300 measured rows whatever the frame cap.
- test_refrender_pso_cold: two cold starts produce different scene_ps hashes; on and off produce identical images.
- test_refrender_gbv: with VI_D3D12_DEBUG=1, zero debug-layer errors. Exits 77 while the debug layer is unavailable.

MUST-RUN (W2): every test above except test_refrender_gbv, which becomes must-run after OA-5. The integrator runs W2 at the interactive desktop.

### `tune_core` — Track A, wave 2

- **Owned paths:** src/tune/**; tests/unit/tune/**; config/games/** (shipped manifests only; *.local.json overlays are git-ignored learn-mode outputs)
- **Depends on:** p1_scaffold, capture, telemetry, procctl
- **Privileges:** Tests need none: every external effect is injected through fakes. At run time, ETW capture needs OA-4. Without it, only the stand-in's in-process capture mode works.
- **Estimated size:** 5000 lines

**Spec.**

LIBRARY
vi_tune, STATIC, linking vi_capture, vi_telemetry, vi_procctl, vi_runtime and vi_core. Every external effect sits behind an interface: ICapture, ITelemetry, IProcCtl, IFileSystem, IClock, IProcessLauncher, IElevationProbe. Tests run with VI_NATIVE_DATA_DIR set to a temp dir and a fake file system.

(a) Game manifests: config/games/<id>.json
- Schema v1. Parsed with vi::json::parse with duplicate keys rejected; unknown keys are errors.
- Optional git-ignored overlay <id>.local.json written by learn mode. It is deep-merged, and may only fill fields marked learnable.
- Fields:
  - schema, id, display_name, d3d_api, stores{}
  - install_discovery[]
  - process_match{image_names[], provenance, fallback}
  - launcher_images[]
  - anti_cheat{vendor, kernel, forbidden_in_game_dir[], max_tier}
  - settings_files[{role, format json_pointer|xml_value_attr|binary, path with {KNOWNFOLDER:...} or {DATA_DIR}}]
  - knobs{name:{file, locator, values|range, provenance in-tree|observed-on-this-machine|unverified}}
  - knobs_from{kind:'cli_schema', args[]}
  - launch_modes{name:{kind direct|uri|manual|forbidden_for_sweeps, ...}}
  - benchmark{kind cli|menu_only|none, ...}
  - capture{preferred, fallback}
  - artifacts{}
- Loader rules:
  - reject kernel:true combined with any direct mode or with max_tier above T2;
  - WRITE plans may only touch knobs whose provenance is in-tree or observed-on-this-machine; unverified knobs are read-only;
  - a forbidden_for_sweeps mode can never be selected.
- Shipped manifests:
  - refrender.json: launch direct {BIN_DIR}/refrender.exe --bench-frames {frames} --warmup-frames {warmup_frames} --out {run_dir}. Settings at {DATA_DIR}/refrender/settings.json in json_pointer format. knobs_from cli_schema with ['--dump-settings-schema'], so feature values added in wave 3 appear without any edit. Benchmark kind cli. Capture preferred etw, fallback inproc. anti_cheat none, max_tier T3. The refrender CLI flags are a contract fixed by this design.
  - gtav_enhanced.json, a SKELETON with sourced facts only:
    - display_name;
    - anti_cheat {vendor BattlEye, kernel true (a conservative assumption that gives the stricter policy), forbidden_in_game_dir [d3d9.dll, dxgi.dll, dsound.dll] from the BattlEye FAQ (research json:291-293), max_tier T2};
    - launch_modes {manual (default: the owner presses Play in the platform launcher, as Rockstar requires; research json:296-298), online forbidden_for_sweeps};
    - a note that Story Mode '-nobattleye' exists since TU 1.69 and is set by the owner in the launcher, never by vi_tune.
    - Store IDs, image names, settings paths, knob locators and values, and benchmark are EMPTY until learn mode observes them. The GTA V research topic never ran, and CLAUDE.md forbids guessed file-format constants.
    - capture preferred etw, fallback none.
  - _template.json: everything empty or UNVERIFIED, for future titles such as GTA VI's official PC release.

(b) Settings formats
- json_pointer: RFC 6901 on a clone() of the Value, keeping key order.
- xml_value_attr: a byte-preserving editor. It finds the Nth element with a given local name and replaces only the bytes of its value="..." attribute. Rejects DOCTYPE/ENTITY. Keeps a UTF-8 or UTF-16LE BOM and the encoding.
- binary: snapshot and restore only.

(c) SettingsTxn
- Precondition: no process matches process_match or a launcher. Otherwise refuse with exit 3.
- For each file: read bytes and sha256; UndoJournal.record('settings_file'); copy the backup; atomic_write; re-read and verify.
- OneDrive: if vi::fs::is_under_onedrive is true, warn in plan and doctor, and verify after the write and again after the run.
- Restore writes the backup atomically and verifies it.

(d) GameAdapter
- probe, read_settings, plan, apply, restore, launch, start_benchmark, collect, shutdown. ManifestAdapter implements all of them generically; register_result_parser(name, fn) adds title-specific parsers.
- launch: direct goes to procctl::launch_direct (kernel:false only); uri goes to procctl::launch_uri; manual prompts the owner; then procctl::wait_for_process.
- If the token is elevated, only manual launch is allowed.

(e) Learn-mode primitives
- ProcessObserver: finds new processes that come to the foreground and present frames during a short capture, or else their ancestor chain. Records image, path, file version and the launcher chain.
- SettingsDiff: a bounded recursive snapshot of candidate roots with sha256 per file. After the owner changes ONE setting and quits, it reports the changed files and, for XML, the local name, occurrence and old/new value attribute.
- The output is a proposed overlay with provenance observed-on-this-machine. It never writes game files.

(f) Orchestrator
RunSpec {game, launch_mode, settings_delta, proc_knobs, shape_background=false, power_mode=none (both opt-in, default OFF), warmup, measure (frames for cli benchmarks, seconds otherwise), reps=6, capture auto|etw|inproc, cooldown}.
Steps:
1. Preflight: privilege, AC power, power mode, stale ETW sessions, a pending journal (refuse with exit 6), environment fingerprint.
2. SettingsTxn.
3. PowerModeGuard, only if opted in.
4. BackgroundShaper, only if opted in, after showing its dry-run.
5. Calibration kernel: vi::runtime::run_int_add_chain(1e9) on a P-class thread (cpu_bench.h:88), recording ns and EMI PKG joules as a thermal covariate.
6. Launch and wait for the PID.
7. Start capture (add_target_pid) and telemetry (set_target_pid).
8. Apply process knobs within the tier policy and read them back.
9. A 10 Hz focus sampler.
10. Measure window [qpc_b, qpc_e] after warmup.
11. capture.stop(drain_until_qpc = qpc_e); collect; shut down.
12. Post-run settings verification: re-read every written file; any byte drift from the WritePlan makes the run invalid with reason 'settings_drift'.
13. Restore in reverse order.
14. Write run_###/: frames.csv, telemetry.jsonl, env.json, knobs.json, settings_hashes.json, summary.json.

(g) Validity gates (each failure recorded with its reason)
- Capture health valid.
- Achieved knobs equal the requested ones.
- No power or AC events.
- Foreground for at least 99% of focus samples.
- No settings drift.
- Environment fingerprint (HAGS, driver, refresh) unchanged since sweep start.
- Foreign CPU, WSL and Defender heuristics recorded; 'noisy' is flagged against the null baseline.
- Enough frames for the tail metric: ceil(0.01 n) >= 20, i.e. at least 2000 app frames for a 1% low. (As built: n counts frame times and the rule is exact at n >= 1901; `src/tune/include/vi/tune/gates.h`.)
- FG requested but no Intel_XEFG frame type seen: tag fg_unverified (driver behaviour UNVERIFIED).
- capture_source recorded (in-process runs have only app-cadence and GPU metrics).

(h) Scoring (per run)
- App cadence = MsBetweenAppStart over app frames, falling back to MsBetweenPresents. Display cadence = MsBetweenDisplayChange over displayed frames.
- vi::stats: avg, 1% and 0.1% low (reported only when tail_sufficient, otherwise 'insufficient'; pooled across reps as descriptive only), p99 and p99.9.
- Hitch rate = display intervals longer than 1.5 x the run's median. Also dropped % and DisplayLatency p50/p99.
- The vblank period comes from DXGI SyncQPCTime deltas (in-process) or from the display mode. Never from DWM.
- Bound class from APP cadence:
  - gpu_bound if median MsGPUBusy >= 0.9 x the median app interval;
  - cpu_bound if median MsCPUBusy >= 0.9 x the median app interval;
  - sync_limited if median MsCPUWait >= 0.5 x the median app interval;
  - otherwise mixed.
- PSO compile count, WindowSummary, and joules per app frame.
- Objectives (aware of frame generation):
  - smoothness (default): maximise the app-cadence 1% low; tie-break on lower display hitch rate; constraint DisplayLatency p99 <= limit whenever FG or frame-latency knobs vary;
  - latency: minimise DisplayLatency p99;
  - efficiency: maximise APP fps per PKG watt;
  - cadence_lock (Decision E): minimise the fraction of display intervals not within +-0.5 vblank of 2 vblanks.
  - Display-cadence lows are reported but never used as the objective, because they reward frame generation by construction.

(i) Statistics
- The RUN is the unit, because frames are autocorrelated.
- Interleaved randomized blocks from std::mt19937_64; the seed is recorded.
- reps defaults to 6: an exact paired sign-flip test over 5 blocks can never go below p = 2/32 = 0.0625, while 6 blocks reach 2/64 = 0.031.
- Each candidate is compared with the baseline, paired by block:
  - exact sign-flip p over all 2^n sign assignments;
  - Hodges-Lehmann shift = median of the Walsh averages, with the exact distribution-free interval at the largest achievable confidence <= 95%, and the achieved level recorded. For n=6 the [min, max] Walsh interval has 62/64 = 96.9%;
  - Holm correction across candidates; the rest are grouped as 'indistinguishable'.
- Screening runs (unpaired) get no inference.
- Drift: Spearman rho of the residuals, and of the calibration covariate, against run order; |rho| > 0.5 is flagged.
- A null-workload baseline (refrender object_count=1, shading_iterations=0) at sweep start sets the noise floor.
- Cooldown: until the 10 s mean EMI PKG power is at most the idle baseline + 1 W, or 120 s at most, followed by the calibration kernel.

(j) Planner and optimizer
- grid (capped), ofat, and halving (1 run each, keep the top third, then the full 6-block paired evaluation). The budget is in minutes; plans are deterministic for a seed.
- Resumable from runs/<sweep>/sweep_journal.jsonl; resume first checks that the undo journal is clean.
- The optimizer returns the best valid configuration with its evidence and a WritePlan for --apply (still journaled).

(k) Reports
- report.json (schema v1, canonical, floats via to_chars), report.md and results.csv.
- Frame-time CDF data per configuration.
- Reproducibility block: git commit, PresentMon commit, driver, OS build, environment hash, seed, measured overheads once the campaign provides them, and the PP1 vs IGCL disagreement note.

TESTS: tests/unit/tune (fakes only)
- test_tune_xml_editor: a no-op round trip gives identical bytes; a one-value change touches only those bytes; a UTF-16LE BOM is kept; DOCTYPE is refused.
- test_tune_json_pointer: an edit made on a clone never changes the source.
- test_tune_manifest: unknown keys, out-of-range values and kernel+direct are rejected; a write to an unverified knob is refused; the gtav skeleton loads with zero writable knobs.
- test_tune_settings_txn: a crash between record and write followed by restore gives the original sha256; a live target makes it refuse; post-run drift makes the run invalid.
- test_tune_orchestrator_golden: an end-to-end run with fakes produces report.json byte-equal to a golden file.
- test_tune_gates: each gate is triggered by a crafted fake.
- test_tune_scoring: lows, p99 and hitch rate match hand-computed values; tail insufficiency; bound classes including FG and vsync cases.
- test_tune_stats: sign-flip minimum p for n=5 and n=6 equals 2/32 and 2/64; HL and interval match fixtures; Holm ordering; determinism for a fixed seed.
- test_tune_planner: golden ofat and halving plans; resume continues at the correct run.
- test_tune_learn_diff: the fake file-system diff finds the changed XML attribute.

MUST-RUN (W2): all of the above.

### `b1_bridge` — Track B, wave 3

- **Owned paths:** src/isa_bridge/**; tests/unit/isa_bridge/**
- **Depends on:** b1_patcher, p1_scaffold
- **Privileges:** None.
- **Estimated size:** 2600 lines

**Spec.**

PHASE 1 SCOPE
- PE32+ x64 guests only: Win64 ABI, no red zone, .pdata present. ELF/SysV is deferred (a research open question).
- Images with a TLS directory are refused with 'tls-unsupported'. tls_segment findings are reported, not patched (Phase 2).

(1) Guest test DLL: tests/unit/isa_bridge/guest/bridge_guest.c
- Build: /O2 /GS- /NODEFAULTLIB /NOENTRY, a fixed preferred /BASE chosen in CMake, DYNAMICBASE kept so relocation can also be tested.
- Contents:
  - SSE4a intrinsics _mm_extracti_si64 / _mm_inserti_si64 and the register forms _mm_extract_si64 / _mm_insert_si64 (declared in MSVC intrin.h:649-650, 673-674);
  - _mm_rcp_ps, _mm_rcp_ss, _mm_rsqrt_ps, _mm_rsqrt_ss;
  - __cpuid, __rdtsc, __rdtscp;
  - imports kernel32!QueryPerformanceCounter, kernel32!RaiseException, and a fake vi_hle_test.dll!hle_add that only the HLE registry can resolve.
- Define int _fltused = 0; if the linker asks for it.
- The test first asserts through the vi_recomp scan that the DLL really contains EXTRQ/INSERTQ (both forms), RCPPS/RSQRTPS, CPUID and RDTSC, so it cannot pass vacuously if the compiler chose other encodings.

(2) GuestModule::load(path, LoadOptions{require_preferred_base, PatchPolicy})
- Parse with the vi::recomp loader. Refuse non-x64, non-PE32+ and TLS images.
- GuestAddressSpace::reserve(image_base, size_of_image + 8 MiB code cave + 64 KiB data). Fallback is allowed unless require_preferred_base is set.
- Copy headers and sections via allocate(). Apply DIR64 relocations only when not at the preferred base.
- ImportResolver, in order:
  - the HLE registry (register(dll, name, fn));
  - an explicit allow-list of host exports, resolved with GetModuleHandleW/GetProcAddress;
  - otherwise a generated fail-loud stub that raises a custom exception carrying (dll, symbol).
  - Delay-load imports are refused.
- Patching: plan_patches + emit_patches with region_base = the cave base. rel32_reachable is asserted. The loader fills the data area: CPUID profile, and the TSC base and multiplier from QueryPerformanceFrequency and a measured host TSC rate.
- W^X: section protections follow their characteristics; the cave is RX after writing; the data area is RW on its own page; FlushInstructionCache.
- Unwind:
  - RtlAddGrowableFunctionTable (winnt.h:23867) for the image .pdata with RangeBase = image base, and a second growable table for trampolines. RtlDeleteGrowableFunctionTable (:23887) on unload.
  - Trampoline UNWIND_INFO, version 1: the trampoline's own UWOP_ALLOC_SMALL (2) / UWOP_ALLOC_LARGE (1) codes at their real prolog offsets (Microsoft Learn, x64 exception handling), followed by a copy of the containing guest function's unwind codes re-emitted at prolog offset 0 so they always apply. A virtual unwind from any trampoline instruction then reaches the guest function's caller.
  - Chained unwind info is not used, because Microsoft Learn says an additional fixed allocation is unsupported there. This encoding is our own design and UNVERIFIED; test_bridge_unwind_trampolines decides.
  - If it cannot pass, b1_bridge ships the fallback instead: refuse stack-using trampolines inside functions with EHANDLER or UHANDLER. The test then asserts that refusal, and the wave report says so.
- VEH: install the existing sse4a VehBridge for VehTrap sites, and remove it on unload.
- unload() reverses everything; GuestAddressSpace::regions() confirms the release.

(3) CLI: vi_isa_bridge (src/isa_bridge/tool)
- load <dll> [--report r.json] [--policy p.json]: prints base and whether it is at the requested base, the import table, patch counts per class and method, and unwind registration.
- call <dll> <export> [u64 args]...

TESTS: tests/unit/isa_bridge
- test_bridge_load_preferred: no relocations applied; imports resolved per policy; the stub for an unresolved import raises the custom exception with the correct (dll, symbol).
- test_bridge_load_relocated: the test reserves the preferred range first; relocations are applied and results are identical.
- test_bridge_diff: every export with 1000 seeded inputs. Patched native == reference model (sse4a.h, the IeeeDeterministic model, the CPUID table, the TSC formula) == a VEH-only run of the unpatched image (SSE4a paths).
- test_bridge_seh: a guest RaiseException is caught by a host __try/__except across guest frames, which proves the .pdata registration.
- test_bridge_unwind_trampolines: at every trampoline instruction boundary, RtlLookupFunctionEntry and RtlVirtualUnwind (winnt.h:23902/23931) recover the expected guest-caller RIP and RSP.
- test_bridge_wx: VirtualQuery shows no RWX page.
- test_bridge_unload: the reservation is released, the function tables are deleted, and the VEH is removed.

MUST-RUN (W3): all of the above.

### `b2_ir` — Track B, wave 3

- **Owned paths:** src/gpu_xlat/include/vi/gpu_xlat/{ir.h,semantics.h,interp.h}; src/gpu_xlat/ir/**; src/gpu_xlat/interp/**; tests/unit/gpu_xlat/test_ir_*.cpp; tests/unit/gpu_xlat/test_interp_*.cpp
- **Depends on:** b2_decoder, b2_corpus
- **Privileges:** None.
- **Estimated size:** 3500 lines
- **External inputs:**
  - docs/vendor/amd_rdna2_isa.pdf (on disk) for instruction semantics

**Spec.**

(1) IR: vi/gpu_xlat/ir.h
- Kernel {blocks, entry, KernelInfo}. KernelInfo comes from code_object: wave size, sgpr/vgpr counts, descriptor enable bits, group segment, kernarg layout and denorm mode.
- Block {instrs, succs, preds}.
- Typed SSA values: i1, i32, i64, f32, f16, lanemask32.
- State registers (SGPR s0..s105, VCC, EXEC, SCC, M0) and VGPRs are variables lowered to SSA by on-the-fly construction in the style of Braun et al.
- Every VALU write carries an explicit EXEC predicate.
- A uniform/divergent lattice per value.
- The CFG is built from s_branch, s_cbranch_* and s_endpgm. s_setpc_b64, s_swappc_b64 and s_getpc_b64 are rejected with an error; b2_corpus tests guarantee the corpus has none.

(2) Semantics: semantics.h and ir/semantics_*.cpp
- Hand-written per opcode, for EXACTLY the opcode set the decoder finds in the corpus. The test computes that set.
- Each entry cites a section and page of docs/vendor/amd_rdna2_isa.pdf, and the ACO README-ISA errata where relevant (KNOWLEDGE_INDEX.md:114).
- An opcode without semantics is a translation error that names it. There is never a silent default.

(3) Passes
- SSA construction, constant propagation, DCE, and removal of readfirstlane on values already known to be uniform.
- Structurization is deferred; the backend uses a PC dispatcher.

(4) Interpreter: vi/gpu_xlat/interp.h, a wave32 CPU interpreter over the IR
- The grid is split into workgroups, and workgroups into waves of 32 lanes. The waves of one workgroup run as cooperative steppers, round-robin until s_barrier or the end, sharing an LDS array sized by group_segment_fixed_size.
- Global memory: registered host buffers mapped to synthetic 64-bit VAs, with bounds checks. An out-of-bounds access is an error carrying pc, lane and address.
- Kernarg segment: built from the manifest args at the metadata offsets; hidden code-object-v5 args are zero-filled.
- Initial SGPR/VGPR state follows the descriptor's enable bits, as in AMDGPUUsage 'Initial Kernel Execution State'. The exact gfx1030 layout is UNVERIFIED until the first corpus test confirms it.
- Float operations follow the descriptor's denorm mode; integer operations are bit-exact.
- Workgroups run in parallel on vi::runtime::JobSystem. Output is deterministic because workgroups write disjoint data or use order-independent atomics.

TESTS
- test_ir_build: every corpus kernel translates, and its block successors equal those derived from the objdump branch targets.
- test_ir_unknown_opcode: an opcode without semantics gives an error that names it.
- test_interp_corpus: every kernel with seeds 1, 2, 3 matches the C++ reference: bit-exact for integer kernels, within ulp_budget for float kernels.
- test_interp_divergence: k06 and k07 match per lane, and EXEC is restored at reconvergence.
- test_interp_lds_barrier: k08 with 1 to 4 waves per group.
- test_interp_oob: the error carries pc, lane and address.
- test_interp_determinism: 1 worker and 8 workers produce identical bytes.

MUST-RUN (W3, requires b2_decoder): all of the above.

### `refrender_features` — Track B, wave 3

- **Owned paths:** src/refrender/features/{xess_*,xell_*,xefg_*,dstorage_*}.{h,cpp}; tests/unit/refrender/test_feat_*.cpp
- **Depends on:** refrender_core
- **Privileges:** None.
- **Estimated size:** 1900 lines
- **External inputs:**
  - Pinned XeSS 3.0.2 SDK DLLs in third_party/xess (verified in Phase 0)
  - Pinned DirectStorage 1.4 (verified in Phase 0)

**Spec.**

BUILD
Files go under src/refrender/features/ and are picked up by refrender_core's OBJECT-library glob. The SDK include dirs and the VI_REFRENDER_HAVE_* defines were pre-wired by refrender_core, so no core file is edited.
SDK DLLs are loaded dynamically from the exe directory with LoadLibraryExW and GetProcAddress, using the exact header names (same policy as vi/gpu_ext/xess_probe.h). A missing DLL registers the feature as unavailable, and selecting it then exits 5.

(1) IUpscaler 'xess_sr'
- xessD3D12CreateContext (xess_d3d12.h:124).
- xessGetOptimalInputResolution (xess.h:269) gives the input extent. STATE.md measured Balanced at 960x600 for a 1920x1200 output.
- xessD3D12BuildPipelines (:143), then xessD3D12Init (:161).
- Per frame: xessD3D12Execute (:184) with colour, depth, motion and output, using the core's Halton jitter, plus xessSetVelocityScale/xessGetJitterScale (xess.h:317/280) as needed.
- xessDestroyContext (:297) on shutdown.

(2) ILatencyHook 'xell'
- xellD3D12CreateContext (xell_d3d12.h:28) and xellSetSleepMode (xell.h:161).
- Per frame: xellSleep(frame_id) (:177) before the simulation, and xellAddMarkerData (:186) for simulation, render-submit and present start/end.
- xellGetFramesReports (:236) feeds the xell_* columns.
- xellDestroyContext (:153).

(3) IPresentPath 'xefg' (requires xell)
- xefgSwapChainD3D12CreateContext (xefg_swapchain_d3d12.h:120), xefgSwapChainD3D12InitFromSwapChainDesc (:216), xefgSwapChainD3D12GetSwapChainPtr (:232), xefgSwapChainSetLatencyReduction (xefg_swapchain.h:431).
- Per frame: xefgSwapChainD3D12TagFrameResource (:255) for the HUD-less colour, depth and motion; xefgSwapChainTagFrameConstants (:365); xefgSwapChainSetPresentId (:390); xefgSwapChainSetEnabled (:377).
- After Present: xefgSwapChainGetLastPresentStatus (:401). Its framesPresented (:303) goes into fg_frames_presented; this is the ground truth for generated frames.
- xefgSwapChainDestroy (:421).
- Statistics read through the proxy swap chain include generated frames (xess_fg_developer_guide_english.md:1032-1050).
- Markers emit PresentFrameType(Original) for application frames only.

(4) IStreamer 'dstorage'
- Asset pack {data_dir}/refrender/assets.bin: N x 4 MiB blocks filled with dstorage_test_pattern_fill, so every byte can be verified.
- DStorageGetFactory, then CreateQueue with source FILE (dstorage.h:59) and destination BUFFER (:80), then OpenFile (:993).
- EnqueueRequest per block into a default-heap ring, paced to stream_mb_per_s; then EnqueueSignal (:1141) and Submit (:1146).
- The orchestration thread uses apply_thread_policy(ThreadPolicy{.efficiency_class = vi::runtime::system_topology().efficiency_class().efficiency_class, .qos = vi::runtime::QosLevel::Eco}).
  - Code comment (Decision D): LP-E has no L3, so streaming does not compete with the P-cores or the L3.

TESTS (RUN_SERIAL; exit 77 only if the SDK DLL or a D3D12 device is missing)
- test_feat_xess_sr: 64 headless frames, Balanced at 1920x1200 output. The input extent equals the xessGetOptimalInputResolution result; Execute succeeds every frame; the output is not constant.
- test_feat_xell: report frame IDs are a subset of the submitted IDs and are monotonically increasing.
- test_feat_xefg_window: 240 windowed frames with frame_gen=on and xell=on.
  - GetLastPresentStatus succeeds and framesPresented >= 1 every frame;
  - DXGI last_present_count rises by at least the number of app frames;
  - frame_gen=on with xell=off is rejected with exit 4.
- test_feat_dstorage: streaming 64 MiB, dstorage_test_pattern_first_mismatch finds no mismatch, and completed bytes equal requested bytes.
- test_feat_registry_schema: refrender --dump-settings-schema lists xess_sr, xell, xefg and dstorage with their availability.

MUST-RUN (W3): all five. xefg_window needs the interactive desktop.

### `tune_cli` — Track A, wave 3

- **Owned paths:** tools/vi_tune/**; tests/unit/tune_cli/**
- **Depends on:** tune_core, refrender_core, capture, telemetry, procctl
- **Privileges:** None for doctor, plan, report, recover, learn and in-process sweeps. ETW sweeps need OA-4. If the process is elevated, only manual launches are allowed.
- **Estimated size:** 1900 lines

**Spec.**

EXECUTABLE
vi_tune, built from tools/vi_tune via the EXISTS-guarded add_subdirectory added in wave 0.

COMMANDS
- doctor [--json] [--strict]: a one-screen readiness report with fix-it text. It covers:
  - capture privilege (Performance Log Users, elevated, or a UAC-filtered admin) and the elevation policy;
  - AC power, effective power mode, HAGS, refresh mode;
  - WSL VM and Defender heuristics;
  - Documents under OneDrive;
  - pending undo-journal entries;
  - competing ETW sessions (QueryAllTracesW names, listed);
  - Graphics Tools (whether D3D12GetDebugInterface succeeds);
  - PresentMon promoted, ISA XML present;
  - known games and their learned status.
  --strict exits 1 when something blocks the requested capture mode.
- games list | games show <id>: merged manifest plus overlay, with the provenance of each knob.
- plan <game> --set k=v... [--shape] [--power-mode M] --dry-run: the exact byte diff of every settings file (unified diff for text, hex ranges for binary), the shaping plan, power change, launch mode and capture mode. Nothing is applied.
- run <game> ...: a single RunSpec.
- sweep <game> --plan ofat|grid|halving --knob k=v1,v2... [--reps 6] [--budget-min M] [--objective smoothness|latency|efficiency|cadence_lock] [--capture auto|etw|inproc] [--frames N] [--seed S] [--resume DIR]:
  - a progress line with ETA against the budget;
  - Ctrl+C stops gracefully, restores state, and leaves the sweep resumable.
- report <dir>: regenerates the reports deterministically.
- recover [--dry-run]: UndoJournal.restore_all() with per-entry results. It is the only way to clear an exit-6 refusal.
- learn <game>: interactive and read-only.
  - ProcessObserver: the owner launches the game from its launcher and confirms the right process.
  - SettingsDiff: the owner changes ONE setting, quits, names the knob, and repeats.
  - Writes config/games/<id>.local.json (git-ignored) with provenance observed-on-this-machine. Never writes game files.

POLICIES
- A SetConsoleCtrlHandler handler stops the orchestrator and restores state.
- When the token is elevated, only manual launch is allowed; anything else exits 7 with an explanation.
- Shaping and power-mode changes need explicit flags and print the dry-run first.
- Exit codes:
  - 0 ok; 2 usage; 3 game running / settings locked; 4 manifest invalid;
  - 5 capture mode unavailable; 6 pending journal; 7 elevated launch refused; 8 all runs invalid.

TESTS: tests/unit/tune_cli (each test sets VI_NATIVE_DATA_DIR to a temp dir)
- test_tune_cli_doctor: --json parses and contains every key.
- test_tune_cli_plan_dryrun: refrender with --set render_scale=0.5 shows exactly one changed value, and the settings sha256 is unchanged afterwards.
- test_tune_cli_sweep_inproc (LABELS gpu, RUN_SERIAL, needs the desktop):
  - runs sweep refrender --plan ofat --knob render_scale=0.5,1.0 --reps 2 --frames 300 --capture inproc;
  - report.json validates and has 4 runs, each valid or invalid with a recorded reason;
  - settings are restored byte-identical.
- test_tune_cli_recover: an injected pending settings entry is restored, and a second recover is a no-op.
- test_tune_cli_elevation_policy: a fake elevated token makes uri/direct launches exit 7.
- test_tune_cli_learn_diff: a scripted learn session on a fake game directory produces an overlay with observed provenance.

MUST-RUN (W3): all of the above. The integrator runs W3 at the interactive desktop.

### `a_validation` — Track A, wave 4

- **Owned paths:** tests/integration/capture_oracle/**; tests/integration/procctl_self_vs_external/**; tests/integration/tune_e2e_etw/**
- **Depends on:** capture, telemetry, procctl, refrender_core, refrender_features, tune_cli
- **Privileges:** Performance Log Users (OA-4) for the capture_oracle and tune_e2e_etw tests. None for procctl_self_vs_external. No admin.
- **Estimated size:** 900 lines
- **External inputs:**
  - OA-4 (Performance Log Users, signed out and back in) for the privileged tests
  - The interactive desktop

**Spec.**

PURPOSE
Cross-component integration tests. Each test lives in its own tests/integration/<dir>/ and is picked up by the wave 0 glob. LABELS integration, RUN_SERIAL, TIMEOUT 3600. Wave 4 does not close until the privileged tests have RUN and PASSED.

(1) capture_oracle (privileged, gpu)
- Launch refrender through procctl::launch_direct with pm_markers=on, --bench-frames 900, --warmup-frames 120.
- Run vi_capture live on its pid, and stop it with drain_until_qpc = the last in-process present_end.
- Assert:
  (a) the ETW app frames whose AppFrameId (the provider frameId) is in the measured range are exactly the in-process frame_id set, with none missing or extra;
  (b) every matched record has FrameType Application;
  (c) PresentStartTime lies within [qpc_present_begin, qpc_present_end] of its in-process row. This is a same-timebase consistency check, not a timing threshold;
  (d) health.valid().

(2) capture_oracle_fg (privileged, gpu)
- Same run with frame_gen=on and xell=on.
- Assert (a) to (d) for APP frames only.
- Generated frames are counted and logged as an observation, never asserted. Whether the driver emits Intel_XEFG frame types is UNVERIFIED; the campaign records it.

(3) procctl_self_vs_external (no privilege)
- Run 1: refrender with self_cpu_sets=p and self_qos=high.
- Run 2: default refrender with procctl apply(p_only, QoS high).
- Assert: the two summary.json 'self-policy as achieved' blocks are equal.

(4) tune_e2e_etw (privileged, gpu)
- vi_tune sweep refrender --plan ofat --knob shading_iterations=8,64 --reps 6 --frames 2400 --capture etw.
- Assert:
  - report.json is valid;
  - in each run, the ETW app-frame count equals the in-process count for the window;
  - settings are restored byte-identical;
  - the undo journal is empty.

MUST-RUN (W4, under gate OA-4): capture_oracle, capture_oracle_fg, procctl_self_vs_external, tune_e2e_etw.

### `b2_backend` — Track B, wave 4

- **Owned paths:** src/gpu_xlat/include/vi/gpu_xlat/{hlsl_emitter.h,dispatch.h}; src/gpu_xlat/backend/**; src/gpu_xlat/tool/**; tests/unit/gpu_xlat/test_gpu_*.cpp; tests/unit/gpu_xlat/test_hlsl_*.cpp; tests/unit/gpu_xlat/golden/**
- **Depends on:** b2_ir, b2_decoder, p1_scaffold
- **Privileges:** None.
- **Estimated size:** 3200 lines
- **External inputs:**
  - The in-tree DXC (vi::dxc: dxcompiler.dll and dxil.dll are deployed by vi_copy_runtime_dlls)

**Spec.**

(1) HLSL emitter: vi/gpu_xlat/hlsl_emitter.h
Shape and state:
- One cs entry per kernel, always with [WaveSize(32)]. WaveLaneCountMin is 16 on this GPU (hardware_profile.json:1066), so wave32 semantics must be forced.
- [numthreads(round_up(wg_x,32), wg_y, wg_z)], with padding lanes removed from the initial EXEC.
- SGPR, SCC, VCC, EXEC and M0 are wave-uniform locals; WaveReadLaneFirst is used where uniformity is asserted.
- VGPRs are individual uint locals, never dynamically indexed arrays.
- Control flow is a wave-uniform pc with a while(true) switch dispatcher.
- VALU writes are predicated on (exec >> WaveGetLaneIndex()) & 1.
- The wave id comes from a groupshared atomic counter, not SV_GroupIndex/32: D3D guarantees no such mapping (hlsl-specs 0048, per the research), and GetGroupWaveIndex is not assumed.
Cross-lane operations:
- ballot -> WaveActiveBallot(p).x; readfirstlane -> WaveReadLaneFirst; readlane -> WaveReadLaneAt.
- ds_bpermute -> WaveReadLaneAt with a non-uniform index. Acceptance by DXC and the driver is UNVERIFIED; test_gpu_wave_ops decides, and the fallback is a groupshared exchange.
Memory:
- LDS becomes groupshared uint[], sized from group_segment_fixed_size. The default limit is 32 KiB. Anything larger needs [GroupSharedLimit] on cs_6_10 with a higher measured MaxGroupSharedMemoryPerGroupCS; otherwise the kernel is refused.
- Global/flat memory is one RWByteAddressBuffer arena (offset = va - arena_base).
- Kernarg is a ByteAddressBuffer.
- 64-bit LDS atomics are refused (AtomicInt64OnGroupSharedSupported=false, :1127).
- Output is deterministic, so it can be golden-tested.

(2) Compile
- IDxcCompiler3 at runtime: -T cs_6_6 (cs_6_10 only when GroupSharedLimit is needed), -HV 2021, -O3, -denorm ftz|preserve from the descriptor's denorm mode, -Qembed_debug.

(3) Dispatch: vi/gpu_xlat/dispatch.h, on vi_gpu
- Kernarg and inputs go through the GPU upload heap via UmaAllocator. These pages are write-combined (CacheCoherentUMA=FALSE), so writes are sequential only.
- The arena lives on a default heap.
- Results come back through readback_buffer; write-combined memory is never read.
- The compute root signature uses root SRV, root UAV and root constants.

(4) Tool: vi_gpu_xlat (src/gpu_xlat/tool)
- translate <obj> --kernel K --out k.hlsl [--dxil k.dxil] [--run --seed N]

TESTS
- test_hlsl_golden: three kernels produce emitted HLSL equal to golden/*.hlsl, deterministically.
- test_hlsl_refusals: a 64-bit LDS atomic, s_setpc, and LDS above the limit each give an error.
- test_gpu_xlat_corpus: every kernel with every seed: GPU output == interpreter output == C++ reference. Integers bit-exact, floats within the ulp budget.
- test_gpu_wave_ops: ballot, readfirstlane and bpermute, including divergent EXEC; records which bpermute lowering was used.
- test_gpu_wavesize_pso: the [WaveSize(32)] PSO is created and WaveGetLaneCount() == 32 is observed.

MUST-RUN (W4): all of the above.

### `campaign` — Track shared, wave 5

- **Owned paths:** docs/measurements/** (new); config/hardware_profile.json and docs/HARDWARE_PROFILE.md (regenerated only through hw_probe and render_profile.py); runs/ (git-ignored, never committed)
- **Depends on:** a_validation, b2_backend, hw_probe_p1, tune_cli, refrender_features, telemetry, capture, procctl
- **Privileges:** Performance Log Users (OA-4) for ETW capture. Never admin. Power-mode changes only with the owner's per-sweep opt-in.
- **Estimated size:** 300 lines
- **External inputs:**
  - OA-6 quiet-machine protocol for every session
  - OA-4 for the capture items
  - OA-7 only for the optional GTA V Enhanced rehearsal (M9)
  - OA-11 per-sweep opt-ins for power mode and shaping

**Spec.**

A measurement-only wave with no product code.
Every result is pasted from real output into docs/measurements/<date>_<id>.md plus a .json file. Nothing is reported that was not run.

QUIET-MACHINE PROTOCOL (each session)
- AC power, lid open, a fixed and recorded power mode.
- wsl --shutdown beforehand; apps closed; no Defender scan running (doctor heuristics clean).
- 10 minutes idle.
- Archive vi_tune doctor --json.

MEASUREMENTS
- M1: full hw_probe re-run. Closes the FMA anomaly in STATE.md (P-core vs LP-E). Regenerates config/hardware_profile.json and docs/HARDWARE_PROFILE.md, including the phase1 section.
- M2: capture overhead. refrender with fixed frames, in-process only vs ETW on, 6 paired blocks. Report the change in app-cadence 1% low, the change in PKG W, and vi_capture's LP-E CPU time, with HL intervals.
- M3: telemetry overhead. EMI-only vs the full sampler, change in PKG W.
- M4: null-workload noise floor. Minimal refrender scene with vsync, 6 x 3600 frames: hitch rate, pooled 1% low, repeated-vblank gaps. The Phase 0 profile already shows 5 such gaps in 600 frames.
- M5: frame-generation emission. With refrender FG on, does ETW report Intel_XEFG PresentFrameType or FlipFrameType on driver 32.0.101.8860? Counts vs fg_frames_presented.
- M6: GPU energy cross-validation. RAPL PP1 vs IGCL gpuEnergyCounter under a controlled shading sweep. Decides which one is reported as 'GPU W'.
- M7: procctl open questions.
  - Are process-default CPU sets inherited by children, and do they retarget existing threads?
  - Game Mode allocation flags for a foreground D3D12 app.
  - Does PowerSetUserConfigured*PowerMode need elevation on 26340? Only with the owner's opt-in.
- M8: environment. HAGS state; refrender PresentMode distribution windowed vs borderless; whether hardware independent flip is observed.
- M9 (optional, OA-7): GTA V Enhanced rehearsal.
  - The owner runs learn mode in Story Mode through the platform launcher.
  - Then a small ofat sweep on observed knobs only, tier T2 at most, kernel anti-cheat policy.
  - Stop at the first sign of a kick. Never GTA Online.
- M10: first real refrender sweep with the smoothness objective; archive report.md.

DELIVERABLES
- docs/measurements/*.
- The regenerated hardware profile.
- Measured facts for STATE.md, added by the integration step.

MUST-RUN
None of its own. The integration step re-runs full ctest and check_must_run for every W0-W4 list to prove nothing regressed.

## 4. Owner actions (gates)

- OA-0 (before wave 0): review this revised wave plan and reply CONTINUE; nothing starts before that. If 'the implementation waves NO' meant something else (no implementation this phase at all, or a different ordering), say so.
- OA-1 (gates capture in wave 1, telemetry's IGCL source and refrender's PresentMon markers): approve deleting Tools/PresentBench.exe and Tools/awk.exe from the quarantined PresentMon copy (its only 2 HIGH audit findings), or approve audit_repo.py promote --force with a recorded justification.
- OA-2 (wave 0): choose the PresentMon pin: HEAD 02aa0982 (Version.props 2.7.0, unreleased) or a re-clone of the v2.6.1 tag through the quarantine procedure.
- OA-3 (gates b2_decoder in wave 2 and therefore the rest of B2): approve the trust-on-first-use fetch of AMD_GPU_MR_ISA_XML_2026_08_06.zip through tools/fetch_deps.py. AMD publishes no hash; the licence inside is read before any use, and the exception is recorded in DEPENDENCY_AUDIT.md.
- OA-4 (gates the privileged tests in wave 4 and all live capture in wave 5): once, as admin, run net localgroup "Performance Log Users" %USERNAME% /add, then sign out and back in. Microsoft warns that this group exposes sensitive trace data. The alternative is to run only vi_capture elevated; vi_tune then allows only manual game launches.
- OA-5 (recommended before wave 2 sign-off; required before anyone claims barrier correctness): install the Windows 'Graphics Tools' optional feature (admin) so the D3D12 debug layer and GPU-based validation work (today DXGI_ERROR_SDK_COMPONENT_MISSING, STATE open issue 2).
- OA-6 (gates wave 5): follow the quiet-machine protocol for every measurement session: AC power, wsl --shutdown, apps closed, no Defender scan, 10 minutes idle.
- OA-7 (optional, wave 5 M9): confirm GTA V Enhanced is owned and installed, and do the learn-mode steps yourself in Story Mode through the platform launcher. Set -nobattleye in the launcher only if you want BattlEye off for Story Mode. Never GTA Online during sweeps.
- OA-8 (wave 0, b2_corpus): keep WSL Ubuntu with clang-18/llvm-18 available. If 'wsl -e which ld.lld-18' fails, decide whether installing lld-18 inside WSL is acceptable; otherwise the corpus uses ET_REL objects.
- OA-9 (optional): run the pending sixth research topic (GTA V PC facts) if you want manifest values beyond what learn mode observes. Until then, no GTA V constants are shipped.
- OA-10 (existing STATE open issue 1, optional): repair Visual Studio, then re-run toolchain_integrity.py and delete build/toolchain_overlay.
- OA-11 (per sweep): explicitly opt in to power-mode changes and background shaping after reading the dry-run diff. Both are off by default.

## 5. Risks

- Wave gating: if OA-1 or OA-3 are not given, capture (wave 1) or the whole B2 chain (waves 2-4) slip by whole waves under rule R6. Track A cannot validate end to end until OA-4.
- Live ETW capture is blocked on this token: it is medium integrity, Administrators is deny-only, and it is not in S-1-5-32-559. Joining Performance Log Users exposes sensitive tracing data (Microsoft).
- PresentData is internal, unreleased code (2.7.0-dev). Pin it by hash and re-run the 6 gold ETL tests after every bump. Gold ETLs prove the vendoring is correct, not that capture on Lunar Lake is accurate.
- Whether driver 32.0.101.8860 with XeSS-FG 3.0.2 emits Intel_XEFG frame types is UNVERIFIED. Until campaign M5 answers it, FG runs are tagged fg_unverified and objectives use app cadence.
- Measurement perturbation: ETW capture plus 100 Hz EMI and 10 Hz PDH sampling cost CPU time and package power on the shared 17-37 W budget. Overhead is unmeasured until campaign M2/M3.
- Thermal non-stationarity: DTT/IPF packages are staged (whether they are active is UNVERIFIED). Package power returns to idle while the chassis is still hot, so the calibration kernel and residual drift checks are covariates, not guarantees.
- Statistical power: 6 paired blocks reach a minimum p of 0.031. Small effects will often land in 'indistinguishable'. That is intended, but sweeps become long: budget and halving screening are mandatory.
- The B1 trampoline unwind encoding (replicated guest codes at prolog offset 0, no chaining) is our own design and UNVERIFIED. If it fails, functions with exception handlers lose stack-using trampolines (documented fallback).
- The IeeeDeterministic RCP/RSQRT policy is deterministic but not bit-identical to AMD or Intel approximations. Guests that depend on vendor-exact approximations will still diverge.
- MSVC may not emit EXTRQ/INSERTQ for the SSE4a intrinsics in the bridge guest DLL. The test asserts their presence by scanning, so this fails loudly, but it may force hand-encoded byte blobs.
- B2: clang-18 builtin availability and the flags -mcode-object-version=5 / -mno-wavefrontsize64 are UNVERIFIED on this WSL install. Probes drop kernels or fail the build; a corpus with fewer than 12 kernels fails its test.
- B2 backend: ds_bpermute via non-uniform WaveReadLaneAt, [WaveSize(32)] register pressure on Xe2, and [GroupSharedLimit] on cs_6_10 are all UNVERIFIED until hw_probe_p1 and test_gpu_wave_ops run.
- The AMD ISA XML licence is unknown until the zip is read, and the hash is TOFU only. If redistribution is not allowed, the generated tables stay build-only.
- Anti-cheat: whether BattlEye strips PROCESS_SET_LIMITED_INFORMATION, or reacts to an external ETW consumer or Toolhelp polling, is UNVERIFIED. Kicks are possible; no bans are documented. Story Mode only.
- GTA V knobs come only from learn mode, so the rehearsal depends on the owner's interactive steps and on Rockstar not rewriting or clamping settings.xml. Post-run drift detection marks such runs invalid instead of silently trusting them.
- Documents may be redirected to OneDrive (a C:/Users/<user>/OneDrive/Documents folder exists; whether Known Folder Move is on is UNVERIFIED). Atomic replacement plus cloud sync can produce conflict copies. vi_tune warns and verifies after writing, but cannot prevent sync races.
- RAPL PP1 and IGCL GPU energy disagree at near-idle. Neither is labelled 'GPU W' until campaign M6 cross-validates them under load.
- There is no unelevated CPU or GPU temperature source on this machine. Thermal throttling is inferred only from proxies (limit flags, tdp below request, % Performance Limit, passive limit).
- Graphics Tools are absent, so GPU 'zero validation errors' checks stay vacuous. Enhanced-barrier correctness is UNVERIFIED in every report until OA-5. (OA-5 is done; report.json no longer carries this note.)
- Wave sizes (up to about 12.5k estimated lines across 4 parallel components) are large for one adversarial review. If review capacity is short, a wave may split along its components without breaking R1-R3, because owned paths are already disjoint.

## 6. Appendix — adversarial critique of the draft

Every item below was raised against the *draft*; the revised design in §1–§5 states how each blocking issue was addressed. Kept verbatim for traceability.

### Blocking issues (7)

- WAVE 0 BUILD BREAK (mini_json). p1_scaffold deletes src/recompiler/mini_json.cpp and include/vi/recomp/mini_json.h, but three Phase 0 tests still include and call it: tests/unit/recompiler/test_cfg.cpp:12,208-211; test_compat.cpp:10,175-177; test_lift_diff.cpp:18,226. They use vi::recomp::mjson::parse and mjson::Node. Those files are owned by b1_patcher (wave 1, tests/unit/recompiler/**). The wave 0 integration build therefore fails, unless p1_scaffold edits files it does not own, which breaks R2/R4. Fix (pick one): (a) give p1_scaffold the migration of those three tests to vi::json::parse and remove them from b1_patcher's owned paths; or (b) keep mini_json as a deprecated forwarding shim in wave 0 and let b1_patcher delete it in wave 1.
- ASM_MASM CANNOT BE ENABLED WHERE b1_patcher PUTS IT. b1_patcher calls enable_language(ASM_MASM) in src/recompiler/CMakeLists.txt. The root CMakeLists.txt:1 has cmake_minimum_required(VERSION 3.28), so policy CMP0220 (added in CMake 4.5) is OLD. Under OLD behaviour, enable_language 'had be called in the highest directory common to all targets using the named language directly ... or indirectly through link dependencies' (https://cmake.org/cmake/help/latest/policy/CMP0220.html). cpu_state_x64.asm is compiled into vi_recomp and is explicitly shared with b1_bridge (sibling directory src/isa_bridge) and with the tests, so the call must be in the root CMakeLists.txt. Under R1 only p1_scaffold (wave 0) may edit that file. Add `enable_language(ASM_MASM)` (or add ASM_MASM to project LANGUAGES) to p1_scaffold. ml64 exists: C:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.51.36231/bin/Hostx64/x64/ml64.exe.
- b1_patcher's IeeeExact RCP/RSQRT REPLACEMENT CONTRADICTS ITS OWN INVARIANT AND TEST (b). RCPPS 'SIMD Floating-Point Exceptions: None' (https://www.felixcloutier.com/x86/rcpps), whereas DIVPS raises 'Overflow, Underflow, Invalid, Divide-by-Zero, Precision, Denormal' (https://www.felixcloutier.com/x86/divps); SQRTPS behaves the same way. The replacement sequence therefore sets the sticky MXCSR PE/ZE/DE/IE flags on almost every execution. Test (b), which requires MXCSR to be identical, will fail. A guest running with ZM unmasked will take #XM on rcp(0.0), where native RCPPS never faults. The rule 'MXCSR is never changed' is the wrong invariant. The replacement must STMXCSR, mask all exceptions with LDMXCSR (keeping the guest's DAZ/FTZ/RC), divide, then LDMXCSR the saved value. Note also that RCPPS treats a denormal source as 0.0 (same page), so the reference model must specify how denormal inputs behave.
- THE CPU-STATE HARNESS WILL CRASH ON 'SEEDED RANDOM CpuStates'. run_with_state 'loads every register', but a random RSP corrupts the stack, and a random RFLAGS breaks things too: TF (bit 8) causes single-step exceptions, AC (bit 18) enables alignment-check faults in user mode, and DF (bit 10) violates the Windows x64 ABI requirement that DF is clear at call and return. The spec must fix RSP to a harness-owned stack, mask TF, AC, DF and ID in the random RFLAGS, and mask or restrict random MXCSR exception-enable bits. Otherwise tests (a) and (b) produce faults rather than verdicts.
- b2_corpus KERNELS WILL NOT LINK, OR WILL SILENTLY KEEP UNRESOLVED CALLS, UNDER -nogpulib. The project's own research says: 'Without ROCm device libs or libclc, OpenCL library calls (get_global_id, math) fail at ld.lld --no-undefined' (docs/research/2026-12-09_phase1_research.json:530; PHASE1_RESEARCH_DIGEST.md:251), and STATE.md records get_global_id becoming an unresolved call. The vi_amdgcn.h shim only maps the id builtins. These kernels use OpenCL library functions that have no definition without device libraries: k04 (fma/fmin/fmax/floor/fabs/copysign), k08 (barrier(CLK_LOCAL_MEM_FENCE)), k09 (atomic add) and probably k14. When ld.lld-18 is absent (UNVERIFIED), the ET_REL fallback keeps the undefined calls silently, and the tests (ELF magic, s_endpgm present) would pass anyway. Fixes: map them in the shim to __builtin_fmaf, __builtin_floorf, __builtin_fabsf, __builtin_copysignf, __builtin_fminf, __builtin_fmaxf, __builtin_amdgcn_s_barrier plus __builtin_amdgcn_fence, and __atomic_fetch_add/__opencl_atomic_fetch_add. Add tests asserting zero undefined (UND) symbols in llvm-readobj --symbols and no s_swappc_b64/s_setpc_b64 call sequences in any .s file.
- capture's GOLD-ETL ACCEPTANCE TEST WILL NOT MATCH AS SPECIFIED. The default gold header (Tests/Gold/test_case_0.csv:1) contains MsVideoBusy, MsPCLatency, MsClickToPhotonLatency, MsAllInputToPhotonLatency, FrameType and MsInstrumentedLatency. The upstream harness therefore runs the console with --track_gpu_video, --track_pc_latency, --track_frame_type and --track_app_timing, with input tracking left on (Tests/PresentMon.cpp:263-288). CaptureConfig has no track_gpu_video, track_input or track_pc_latency, so mTrackGPUVideo, mTrackInput and mTrackPcLatency (PresentMonTraceConsumer.hpp:342-348) stay false. mTrackGPUVideo also changes what GPUDuration means (any node vs non-video nodes, :183-184), so MsGPUBusy differs as well, not just the excluded columns. Two more gaps: string columns need PresentModeToString, RuntimeToString and FrameTypeToString, which live in the console app (PresentMon/CsvOutput.cpp:25-70), not the staged subset; and the Application column needs the process-event path (DequeueProcessEvents, PresentMon/OutputThread.cpp:176-224). Add these three flags plus a process-name map, and vendor or reimplement the three string formatters (MIT).
- LIVE CAPTURE PRIVILEGE (owner action, still unresolved). Real-time ETW fails for this token, which is medium integrity with Administrators deny-only and no S-1-5-32-559 (research: whoami /groups; StartTraceW docs). Until the owner joins Performance Log Users and signs out and back in, or runs elevated, none of these can run: capture test_live, tune_core's etw capture mode, the wave 4 campaign, and the GTA V rehearsal (its manifest says 'preferred etw, no fallback'). Only the stand-in's inproc mode works. The design acknowledges this, but wave 4 must be gated on it explicitly, not degrade to skips.

### Unverified API usages (12)

- gtav_enhanced.json and gtav_legacy.json values have no on-disk research backing. The sixth research topic (GTA V PC) never ran (STATE.md 'Phase 1 research - 5 of 6 topics'), and grepping docs/ finds none of these: steam_appid 3240220, image name GTA5_Enhanced.exe, settings path '{Documents}/Rockstar Games/GTAV Enhanced/settings.xml', Profiles/*/pc_settings.bin and cfg.dat, the codes ResScalingType {0..4}, AAType {0..2} and SamplingMode {4..8}, and -benchmark/-benchmarkFrameTimes/-benchmarkIterations/-benchmarkPass. Only -nobattleye (TU 1.69) is sourced (research json:297). CLAUDE.md forbids guessed file-format constants, and these values would be WRITTEN into the owner's settings.xml. Ship them as empty and let 'learn' mode fill them, or keep them read-only until observed on this machine.
- IGCL: the design reads 'the 5 gpu*Limited flags' as items with bSupported/type==CTL_DATA_TYPE_DOUBLE. They are plain `bool` fields (igcl_api.h:6731 gpuPowerLimited, :6735 gpuTemperatureLimited in the PresentMon copy) with no support bit. A value of false cannot be told apart from 'unsupported'; cross-check against ctlFrequencyGetState throttleReasons.
- vi::runtime API: `apply_thread_policy{efficiency_class = system_topology().efficiency_class()}` does not type-check. Topology::efficiency_class() returns `const CoreClass&` (src/runtime/include/vi/runtime/topology.h:94), while ThreadPolicy::efficiency_class is `std::optional<uint8_t>` (thread_policy.h). It needs `.efficiency_class`.
- vi_add_test only accepts SOURCES/LIBS/LABELS (src/core/CMakeLists.txt:10-19). RUN_SERIAL, ENVIRONMENT (VI_GPU_CORPUS_DIR) and the per-test Agility exports must use set_tests_properties/target_* after the call, or p1_scaffold must extend vi_add_test (it owns src/core/**).
- Citation errors in the design: safe_extract is at tools/fetch_deps.py:65, not 165-188 (those lines are github_release); HostFeatures::from_json_text is at compat.h:45, not :30; 'existing fetch_deps tests still pass' refers to tests that do not exist (tests/python only has test_audit_repo, test_ingest_dump, test_ingest_ref_docs).
- PresentData angle-bracket includes are not covered by the planned include-closure check, which scans only #include "...". mc/*.cpp include <PresentData/PresentMonTraceConsumer.hpp>, and mc/FrameMetricsMemberMap.h:6 includes <IntelPresentMon/PresentMonAPI2/PresentMonAPI.h>. If the upstream root ever ends up on an /I path, the excluded header resolves silently. Extend the check to angle includes with project-relative prefixes.
- win/WinAPI.h:4 (staged) unconditionally does `#define _WIN32_WINNT 0x0603`, while vi_pm_* targets define /D_WIN32_WINNT=0x0601. Qpc.cpp and Hash.cpp therefore get C4005, so the vendored build cannot meet a 0-warning gate as specified.
- PowerSetUserConfiguredACPowerMode/DC: Microsoft Learn lists no privilege requirement, and says the user mode 'can be overridden by other system signals'. Elevation on build 26340 and interaction with Lenovo/Intel DTT remain UNVERIFIED (the design says so). The declarations sit behind NTDDI_VERSION >= NTDDI_WIN11_GA (powrprof.h:440). That is fine under vi_build_flags (sdkddkver.h:233-240 then defaults NTDDI to WDK_NTDDI_VERSION), but not inside any 0x0601 vendored target.
- clang-18 flags `-mcode-object-version=5 -mno-wavefrontsize64`: STATE.md verified only `clang-18 -x cl -cl-std=CL2.0 -target amdgcn-amd-amdhsa -mcpu=gfx1030 -nogpulib -O3 -c`. The added flags are UNVERIFIED on this WSL install.
- B2 decoder text equality vs llvm-objdump-18: LLVM mnemonics carry encoding suffixes (_e32/_e64/_dpp/_sdwa) and use LLVM operand syntax, while the 2026 AMD XML uses its own instruction names. 'Mnemonics are equal' is UNVERIFIED and will likely need an alias table. Compare boundaries, encoding and opcode first, and treat text equality as a secondary check.
- Whether driver 32.0.101.8860 with XeSS-FG 3.0.2 emits Intel-PresentMon PresentFrameType/FlipFrameType for generated frames is UNVERIFIED (research). The fg_unverified gate is correct; no test may assume it.
- config/hardware_profile.json:2358-2361 records refresh_hz 60 but dwm_refresh_hz 100 and dwm_compose_hz 100 (dwm_refresh_period_ms 10), while the measured vsync display interval p50 is 16.6659 ms. DwmGetCompositionTimingInfo is unreliable on this machine (cause UNVERIFIED). No component may derive the refresh period from DWM timing; use DXGI SyncQPCTime deltas or the display mode.

### Missing pieces (18)

- The design text is truncated after refrender_features' TESTS. The specs for b1_bridge, b2_ir, b2_backend, hw_probe_p1, the vi_tune CLI (tools/vi_tune/**), the wave 4 campaign and the explicit wave-assignment table were not reviewable. Wave membership above is inferred from depends_on.
- refrender_core must pre-wire the SDK headers for the feature OBJECT library. vi_gpu_ext adds vi::xess and vi::directstorage include dirs PRIVATELY with VI_GPU_EXT_HAVE_* defines (src/gpu_ext/CMakeLists.txt:24-37), so wave 2's xess_*/xell_*/xefg_*/dstorage_* sources cannot compile unless refrender_core's wave 1 CMakeLists already adds these to vi_refrender_features. Otherwise refrender_features must edit a core file, which R1/R2 forbid.
- A Log.h shim that forwards to vi::log would need vi_core, which PUBLIC-links vi_build_flags (src/core/CMakeLists.txt:3). That leaks _WIN32_WINNT=0x0A00, /arch:AVX2 and /W4 into vi_pm_presentdata/vi_pm_metrics, contradicting 'neither links vi_build_flags'. Make the shim a pure no-op, or a function-pointer sink that vi_capture installs at runtime, with no link dependency.
- vi::json::Value has shared-reference semantics. Arrays and objects are held in shared_ptr (src/core/include/vi/core/json.h:22-23), and operator[] mutates in place (src/core/json.cpp:8-15), so `Value b = a; b["k"] = x;` also changes a. tune's baseline-vs-candidate settings, json_pointer edits, refrender --set overrides and RunSpec copies will alias silently. p1_scaffold's json additions need deep_clone() (or copy-on-write) and a parse option that rejects duplicate keys for settings files.
- capture window-edge handling: PresentEvents complete up to mDeferralTimeLimit (2 s) late, so stop() must keep draining for deferral_s plus 2×poll_ms after qpc_e. Window membership also needs a precise definition: PresentStartTime for app cadence, screen QPC for display cadence. Otherwise the last 1-2 s of every run are truncated or biased.
- There is no owned ETW-vs-in-process oracle test. Something in tests/integration (label privileged) should match capture FrameRecords to refrender frames_inproc.csv by app_frame_id (provider FrameId) and assert equal frame sets, equal FrameType=Application, and PresentStartTime within [qpc_present_begin, qpc_present_end]. This is the stated reason the stand-in exists. tests/integration/* currently has no owner.
- Nothing owns a journal-recovery entry point. The orchestrator refuses to run with pending journal entries (exit 6), but no command such as `vi_tune restore`/`recover` is specified, so a crash mid-sweep leaves the owner stuck with modified settings, power mode and process QoS.
- test_journal_recovery uses std::exit(), which runs atexit handlers and static destructors, so a static guard would restore itself and the test proves nothing. Use TerminateProcess(GetCurrentProcess(),…) or _exit to simulate a crash. Also test a torn, truncated last line in journal.jsonl.
- Post-run settings verification is missing. A game can rewrite or clamp settings.xml on launch or exit (for example when it detects an iGPU). After the run, re-read the file and compare it with the WritePlan; any drift makes the run invalid. Today 'achieved knobs' covers only procctl knobs.
- Per-run environment fingerprint and noise gates are missing. Record HAGS state via D3DKMTQueryAdapterInfo(KMTQAITYPE_WDDM_2_7_CAPS=70, d3dkmthk.h:2692) → HwSchEnabled (d3dkmdt.h:2137); the research left HAGS as an open question that affects GPUBusy. Also record the PresentMode distribution, driver/UMD and OS build, Game Mode CPU-set allocation, battery charging state, and foreign CPU time (non-target processes) during the window. The hardware profile shows the WSL VM 'Ubuntu Running' (config/hardware_profile.json, host_environment.wsl), which is background noise b2_corpus regeneration causes. Preflight should flag vmmem/WSL and Defender scans.
- BackgroundShaper exclusions are incomplete: (1) the target's ANCESTORS (launcher chain; only descendants are excluded); (2) store and launcher processes such as steam.exe and steamwebhelper.exe, plus the Rockstar Games Launcher chain (names UNVERIFIED; research open question json:347), which the research flags as risky to EcoQoS; (3) shell and input processes in the same session (explorer.exe, sihost.exe, ctfmon.exe, TextInputHost.exe) and vi_tune's own console host. EcoQoS on input-method processes can add input latency.
- Elevation interaction is unspecified. If the owner chooses 'run vi_tune elevated' instead of joining Performance Log Users, then launch_uri via ShellExecuteExW('steam://…') starts Steam, and therefore the game, ELEVATED when Steam is not already running, which changes behaviour and widens the attack surface. Specify that URI and direct launches always use the unelevated shell token, for example by splitting into an elevated capture helper and an unelevated orchestrator.
- Per-wave 'must-not-skip' test lists are missing. Many tests exit 77 when an input is absent: PresentMon not promoted, ISA XML not approved, no WSL, no desktop. A wave can then pass with its core tests skipped, the same vacuity STATE.md already notes for GBV. Each wave should list the tests that must actually run on this machine.
- D3D12 validation is unavailable. STATE.md open issue 2 and src/gpu/device.cpp:289 record DXGI_ERROR_SDK_COMPONENT_MISSING, so the enhanced-barriers default path is never validated. Byte equality between legacy and enhanced barriers is a weak proxy on a UMA driver that may tolerate missing barriers. Make the Graphics Tools owner action a prerequisite of the refrender wave, or mark barrier correctness UNVERIFIED in reports.
- pso_cache=cold is not cold. Deleting the app PSO library leaves the driver/OS shader caches. ID3D12Device9::ShaderCacheControl can disable them, but 'may be used only in developer mode' (MS Learn), and Developer Mode is off here (STATE: symlink test skipped). For a real cold-compile knob, salt the shaders per run with a nonce #define compiled at runtime via dxcompiler, which guarantees fresh bytecode hashes.
- B2 backend (truncated spec) must account for: WaveLaneCountMin=16 (hardware_profile.json:1066), so every translated shader needs [WaveSize(32)] for RDNA2 wave32 ballot/readlane semantics; and AtomicInt64OnGroupSharedSupported=false (:1127), so RDNA2 64-bit LDS atomics need emulation or must be excluded from the corpus.
- Docs ownership: no component owns RUNBOOK.md (owner actions: Performance Log Users, Graphics Tools, ISA-XML TOFU approval, PresentMon exe deletion), docs/ARCHITECTURE.md §3 (component map) or docs/PHASE1_DESIGN.md (STATE.md 'Next' step 1 requires saving it). Assign these to the per-wave integration step.
- Anti-cheat handle hygiene is not specified for exit detection. Research says BattlEye and EAC observe even limited handles ('hold such handles only briefly', research json: arXiv 2408.00500 claim). For anti_cheat titles the orchestrator must detect exit by Toolhelp polling plus a create_time check, never by holding a SYNCHRONIZE (T1) handle for the whole run.

### Wave conflicts (8)

- Wave 0: p1_scaffold deletes mini_json, which tests/unit/recompiler/{test_cfg,test_compat,test_lift_diff}.cpp still use. Those files are owned by b1_patcher in wave 1, so wave 0 cannot build without an out-of-ownership edit (see blocking_issues).
- Wave 0 vs wave 1/2: enable_language(ASM_MASM) must live in the root CMakeLists.txt (CMP0220 OLD under cmake_minimum_required 3.28), which R1 limits to p1_scaffold in wave 0. b1_patcher (wave 1) cannot add it in src/recompiler without breaking b1_bridge (wave 2), which consumes the shared cpu_state harness.
- Wave 1 vs wave 2: refrender_features cannot add vi::xess/vi::directstorage include dirs or HAVE_ defines without editing refrender_core's src/refrender/CMakeLists.txt, which it does not own. The core spec must pre-wire them.
- Wave 2 intra-wave dependency: tune_core ships config/games/refrender.json with 'a knob for every refrender setting', including the feature-backed values (upscaler, frame_gen, xell, streaming) and the fg_unverified gate tied to 'frame_gen'. Those names and value sets are defined by refrender_features in the same wave. Either move tune_core to wave 3, or have refrender emit a machine-readable settings schema (e.g. `refrender --dump-settings-schema`, listing registered features) that tune_core consumes at runtime, so no static coupling exists.
- Wave 1 dependency on an approval-gated wave 0 output: b2_decoder needs third_party/amd_isa_xml from vendor_intake's TOFU fetch, which needs owner approval. Without it every decoder test exits 77, wave 1 'passes', and the B2 IR and backend waves build on an unverified decoder. Make the ISA-XML approval a hard gate for wave 1 B2 work.
- tools/vi_tune/** has no visible owner. p1_scaffold adds add_subdirectory(vi_tune) in wave 0, tune_core owns only src/tune/**, and hw_probe_p1 owns tools/CMakeLists.txt in wave 3. Confirm the CLI's owner and wave in the truncated part of the design.
- vendor_intake (wave 0) owns docs/KNOWLEDGE_INDEX.md. Every later component that must cite new sources (CLAUDE.md anti-hallucination rule) has no path to edit it. Route citation updates through the per-wave integration step (R5-style).
- Owner-message ambiguity: the relayed request is 'THE DESIGN IS OK THE IMPLEMENTATION WAVES NO'. The design's summary reads this only as 'do not start'. It can also mean the wave plan itself is rejected. The conflicts above are concrete reasons the plan needs revising either way. Confirm with the owner before any wave starts.

### Scope review (5)

- No hard-line violation found. Nothing uses leaked or pirated builds, NDA or GDKX material, decryption code, injection, VM_* rights or debugger attachment. procctl statically forbids VM_READ/WRITE/OPERATION, CREATE_THREAD, DUP_HANDLE and SUSPEND_RESUME. Microsoft's OB_PRE_CREATE_HANDLE_INFORMATION docs list PROCESS_SET_INFORMATION as strippable and do not list PROCESS_SET_LIMITED_INFORMATION or PROCESS_QUERY_LIMITED_INFORMATION, which matches T2 as the cap for anti-cheat titles. GetProcessInformation needs only PROCESS_QUERY_LIMITED_INFORMATION (MS Learn), so T1 query_state is valid.
- Soft (CLAUDE.md 'Never modify the user's ... OS'): PowerModeGuard calls PowerSetUserConfiguredACPowerMode/DC, which changes a persistent, system-wide user setting, and BackgroundShaper changes QoS, CPU sets and priority of the owner's other processes. Both are journaled, but they should be explicit per-sweep opt-ins, OFF by default, with a dry-run diff shown first. They are currently default orchestrator steps 3-4.
- Policy inconsistency to resolve before implementation: the computed task and docs/ARCHITECTURE.md:20 say 'GPL references may be read and reused privately', but docs/SCOPE_AND_LEGAL.md (revision 2026-12-09, public release planned) says GPL projects are 'read for ideas, never copied'. The design copies no GPL code that I can see, but implementers must follow SCOPE_AND_LEGAL.md.
- Supply-chain rule tension: CLAUDE.md requires binaries 'only from official vendor channels with verified hashes/signatures'. The AMD ISA XML zip uses a trust-on-first-use sha256 because AMD publishes none. The design correctly requires owner approval; record it as a documented exception in DEPENDENCY_AUDIT.md.
- Anti-hallucination rule (CLAUDE.md): the GTA V manifests ship concrete file-format constants and paths that no research or measurement backs (see unverified_api_usages), and they would be written into a commercial game's settings file.

### Improvements (14)

- STATISTICS, reps and tests: with interleaved randomized blocks, the natural test is paired by block. An exact sign-flip or Wilcoxon signed-rank test over 5 blocks has a minimum two-sided p of 2/32 = 0.0625, so it can never reach significance at 0.05. Use at least 6 blocks (minimum p 2/64 ≈ 0.031) or an exact unpaired permutation or Mann-Whitney test (5 vs 5: minimum p 2/252 ≈ 0.008). A percentile bootstrap of a 5-sample median is degenerate: every resample's median is one of the five observed values. Report Hodges-Lehmann shift estimates with exact intervals, apply Holm correction to pairwise comparisons (or compare each config only against the baseline), and treat the run, never the frame, as the unit, since frames are autocorrelated.
- Tail metrics need enough data. At 60 s and 60 fps (n≈3600) the 0.1% low is the mean of about 4 frames. Require ceil(p·n) ≥ 20 tail frames before reporting a low (for the 0.1% low that is about 20k frames, roughly 5.5 min at 60 fps), and otherwise mark it 'insufficient'. Measured noise floor from config/hardware_profile.json frame_pacing 'vsync': a trivial 1280x800 workload already had 5 repeated-vblank gaps in 600 frames, display-cadence 1% low 32.7 fps, p99.9 33.3 ms. Measure a null-workload baseline per sweep and report hitch counts (display intervals ≥ 2 vblanks) relative to it. Otherwise the 'smoothness' objective ranks OS noise.
- Fixed work, not fixed time. refrender advances the camera by frame index (t = frame_index / path_frames) but benchmarks by --bench-seconds, so faster configs cover more of the path and render different content, which biases comparisons. Benchmark a fixed number of frames, or whole path loops, and record the loops covered in summary.json.
- Thermal non-stationarity: Intel DTT and IPF driver packages are staged on this machine (DriverStore: dtt_sw.inf, dtt_ext.inf, ipf_cpu.inf, ipf_acpi.inf; whether they are active is UNVERIFIED). Package power falls back to idle within seconds while the chassis is still hot, so the 'PKG ≤ idle+1 W' cooldown does not reset the turbo budget. Add a short fixed calibration kernel before each run (achieved effective MHz and J/op) as a thermal covariate, compute drift on residuals after removing the config effect (not raw Spearman over mixed configs), and investigate the Intel IPF client API as a possible unelevated temperature source (UNVERIFIED).
- Objectives that account for frame generation: 'efficiency = displayed FPS per PKG W' and 'display-cadence 1% low' both reward FG by construction. The bound class 'GPUBusy ≥ 0.9 × median display interval' also mislabels FG and vsync runs, because FG halves the display interval and vsync pins it at 16.67 ms. Use app cadence (MsBetweenAppStart) for the bound class and the efficiency objective, always pair display smoothness with a DisplayLatency p99 constraint, and for 30-fps-lock runs (Decision E) score cadence error, i.e. the fraction of display intervals not equal to 2 vblanks.
- OneDrive: <home>/OneDrive/Documents exists, so Documents is likely redirected by Known Folder Move (UNVERIFIED; registry not read). Writing GTA V's settings.xml under OneDrive invites sync conflict copies and placeholder or hydration issues with ReplaceFileW. Detect it (SHGetKnownFolderPath path under OneDrive), verify after the write, and warn. Rockstar cloud sync of Profiles/ is also UNVERIFIED.
- ETW session hygiene: stop_stale_sessions should stop a 'VI-Capture-<pid>' session only if that pid is dead (or its create_time differs). Otherwise a second vi_capture instance kills a live capture. A library should not install SetConsoleCtrlHandler or atexit hooks; expose stop() and let the executables own signal handling.
- Vendored build hygiene: compile vi_pm_presentdata/vi_pm_metrics as external code (/external:W0 or /W0, plus /wd4005 for WinAPI.h's _WIN32_WINNT redefinition) so the project's '0 warnings' gate stays meaningful. Keep the hash manifest and include-closure check, extended to angle-bracket includes.
- Capture accuracy: record HAGS (D3DKMT HwSchEnabled) per run, since upstream warns GPU busy can be overstated by about 0.5 ms with HAGS (README.md:75-82). Report measured capture and telemetry overhead (A/B on the stand-in with in-process truth) in every report, and fail a run on any EventsLost, BuffersLost or overflowed present.
- Process-control verification: in test_launch_direct the child should also report GetThreadSelectedCpuSets and the processor numbers observed on its initial thread and on a newly created thread. That answers the research's open questions (do process-default CPU sets retarget existing threads? are they inherited by children?) instead of only checking the process-level value.
- B2 decoder robustness: compare decoded instruction boundaries, encoding and opcode against llvm-objdump as the primary check, keep an explicit, reviewed alias table for mnemonic differences, and cross-check against isa_spec_manager's IsaDecoder (include/amdisa/isa_decoder.h:258-439; C++17 per its CMakeLists.txt:11). Note that its bundled tinyxml2 is 8.0.0 (tinyxml2.h:106-107), so keep it test-only as the design says.
- Telemetry: IGCL's gpu*Limited flags have no support bit, so treat 'false' as unknown unless throttleReasons agrees. Never use DWM timing for the refresh period (hardware profile shows 100 Hz DWM vs 60 Hz mode). Put the RAPL PP1 vs IGCL GPU-energy disagreement (research) in every report until it has been cross-validated under load.
- UX for a masterpiece CLI: `vi_tune doctor` should print a one-screen readiness report with fix-it text: Performance Log Users membership, elevation, AC, power mode, HAGS, WSL VM running, OneDrive redirect, pending journal, Game Bar/overlay ETW sessions, Graphics Tools present. `vi_tune plan --dry-run` should show the exact byte diff of every settings file and every process or power change before anything is applied. Sweeps should be resumable from a run journal, show progress and ETA against the minute budget, and produce reports with frame-time CDFs and traces, CI-annotated rankings with 'indistinguishable' groups, and a reproducibility block (git commit, PresentMon commit, driver, OS build, environment hash, RNG seed).
- Determinism: canonical JSON output with sorted keys only where the schema allows it, a recorded seed in every artifact, and golden-file tests for report.json, results.csv and the planner. Already planned; extend the same rule to refrender's summary.json and the capture CSV, with stable float formatting via to_chars shortest round-trip, as p1_scaffold's csv.h specifies.
