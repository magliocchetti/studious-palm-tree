# Optimization playbook — Core Ultra 7 258V + Arc 140V

This playbook lists the hardware tactics that matter on the one machine studious-palm-tree targets:
a Lenovo Yoga Slim 7 14ILL10 with a Core Ultra 7 258V (4 Lion Cove P-cores, 4 Skymont LP-E cores),
Arc 140V integrated graphics and 32 GiB of memory shared by CPU, GPU and NPU. Each tactic names the
fact it rests on, where that fact comes from, and where the tactic lives in this repository, or says
that it is advice only. Players can read it to see which settings matter on this laptop and why;
engine developers to see what this GPU and CPU reward; researchers to see which claims are measured
and which are not.

A concrete example of why it matters: on paper the PS5 GPU has 2.6× this laptop's FP32 throughput
(10.28 vs 3.99 TFLOPS) and 3.3× its memory bandwidth (448 vs 136.5 GB/s) (`docs/KNOWLEDGE_INDEX.md`
§6.3, §6.4), and the best FP32 rate measured here is 2.54 TFLOPS. A game tuned to 30 fps on the PS5
therefore has no headroom on this laptop at console settings. The levers that remain are fewer
pixels (§1.2), a steady 30 fps cadence (§1.3) and keeping the CPU from taking the GPU's share of the
power budget (§2.3, §2.4). That conclusion is reasoning from the numbers, not a measurement;
`vi_tune` exists to measure it per game.

## How to read this

| Label | Meaning |
|---|---|
| (M) | measured on this machine: `config/hardware_profile.json` (probe of 2026-12-09) unless another record is named |
| (S) | vendor specification, cited in `docs/KNOWLEDGE_INDEX.md` §6 |
| (T) | arithmetic on (S) or (M) values, shown inline |
| (unverified) | neither measured here nor cited |

"Where" names one or more of: **vi_tune** (a knob or objective the tuner sweeps on a game or on the
stand-in renderer), **refrender** (implemented in the stand-in renderer, `src/refrender`),
**runtime** (the shared libraries `src/runtime`, `src/gpu`, `src/gpu_ext`, `src/telemetry`),
**Track B** (`src/recompiler`, `src/isa_bridge`, `src/gpu_xlat`), **build** (compiler options in
the root `CMakeLists.txt`), or **advice only** (not implemented or measured here).

Probe conditions: the committed profile was taken on AC power with Windows' effective power mode at
maximum performance, but at 95 % memory load from open applications, so it is not a quiet-machine
measurement. Capability facts (caps, ISA, topology) do not depend on load; timings are indicative
only. One example, listed among the open issues in `STATE.md`: single-thread AVX2 FMA measured 47
GFLOPS on a P-core and 84 on an LP-E core, most likely a clock limit during the probe rather than a
property of the cores.

No tactic below has a before/after measurement yet. Effects are measured by `vi_tune` sweeps (paired
runs and statistics, §5) and by the measurement campaign, whose output format is described in
`docs/measurements/README.md`. Re-measure after driver, BIOS or OS updates; the profile records Arc
driver 32.0.101.8860, BIOS QSCN33WW and Windows build 26340.

## 0. The envelope

| Resource | Value | Source |
|---|---|---|
| P-cores | 4 Lion Cove, logical processors 0–3, EfficiencyClass 1, CPU set IDs 256–259; 48 KiB L1d and 2.5 MiB L2 each; 12 MiB L3 shared by the P-cores only; up to 4.8 GHz | topology, caches (M); clock (S) |
| LP-E cores | 4 Skymont, logical processors 4–7, EfficiencyClass 0, CPU set IDs 260–263; 32 KiB L1d each; one 4 MiB L2 shared by the four, which is their last-level cache (no L3); up to 3.7 GHz | topology, caches (M); clock (S) |
| SMT | none: 8 logical processors on 8 physical cores | (M) |
| ISA ceiling | AVX2, FMA, AVX-VNNI (+INT8, INT16), AVX-IFMA, AVX-NE-CONVERT, SHA, SHA512, SM3, SM4, VAES, VPCLMULQDQ, GFNI; OS AVX-512 state off; no AVX-512, AMX, AVX10 or SSE4a | CPUID feature list (M); AVX-512 and SSE4a absence also confirmed by executing their instructions, which raised illegal-instruction faults (KNOWLEDGE_INDEX §6.2) |
| SoC power | 17 W base, 37 W maximum turbo, 8 W minimum assured, one budget for CPU, GPU and NPU | (S) §6.2 |
| GPU | Arc 140V (PCI 8086:64A0): 8 Xe2 cores, 1,024 FP32 lanes, 1.95 GHz → about 3.99 TFLOPS FP32; 8 MB GPU L2; 64 INT8 TOPS (XMX) | (S), (T) §6.3 |
| GPU, measured | FP32 FMA 2.54 TFLOPS best, 2.40 median (64 % of 3.99); compute copy 47.1 GB/s copied = 94.2 GB/s read + write; copy engine 37.0 GB/s | `gpu.microbench` (M) |
| Memory | 32 GiB as 8 × 4 GiB modules at 8,533 MT/s; LPDDR5X on a 128-bit bus → 136.5 GB/s theoretical, shared by CPU, GPU and NPU; 8 MB memory-side cache | modules, speed (M, WMI); type, bus, cache (S); bandwidth (T) §6.4 |
| CPU memory bandwidth | read 13.7 GB/s (1 P-core), 30.5 (4 P-cores), 32.5 (4 LP-E cores), 57.2 (all 8) | `cpu.bench.bandwidth` (M) |
| Core-to-core | one-way latency P↔P 118 ns, P↔E 190 ns, E↔E 50 ns | `cpu.bench.pingpong` (M) |
| D3D12 | feature level 12_2; Shader Model 6.10 with the Agility SDK 1.621 runtime next to the executable, verified by running cs_6_6, cs_6_8, cs_6_9 and cs_6_10 kernels (the OS runtime alone reports 6.8); root signature 1.2; raytracing tier 1.1; mesh shader tier 1; variable-rate shading tier 2; sampler feedback 1.0; Enhanced Barriers; Work Graphs tier 1.0 | `gpu.caps`, `gpu.shader_model_verification` (M); OS-runtime value KNOWLEDGE_INDEX §6.3 |
| Memory model | UMA = 1, CacheCoherentUMA = 0, IsolatedMMU = 1, GPU upload heaps supported | `gpu.caps.architecture1`, `gpu.uma_strategy` (M) |
| Waves, groupshared | WaveLaneCountMin/Max 16/32; `[WaveSize(32)]` accepted and honoured; at most 49,152 B of groupshared memory per compute group; no 64-bit atomics on groupshared memory | lane counts and atomics `gpu.caps` (M); wave32 and 49,152 B measured by `hw_probe --only phase1` on 2026-12-10 (M, `docs/PHASE1_DESIGN.md` wave-0 and wave-2 notes; not yet in the committed profile) |
| Display | primary display (the built-in panel) 1920×1200 at 60 Hz; tearing supported; three displays were attached during Phase 1 (60 Hz primary, two at 100 Hz), so DWM timing reads 100 Hz | `gpu_ext.frame_pacing` (M); displays: wave-1 notes in `docs/PHASE1_DESIGN.md` (M) |
| Storage | Samsung MZAL81T0HFLB NVMe SSD, 1 TB | `host_environment.disks` (M) |

## Tactics at a glance

| § | Tactic | Where | Knob or objective a sweep can vary |
|---|---|---|---|
| 1.1 | Spend memory bandwidth first | advice only | none (use 1.2) |
| 1.2 | Fewer pixels: internal resolution and XeSS-SR | refrender, vi_tune | `upscaler`, `xess_quality`, `render_scale` |
| 1.3 | Lock 30 fps to two vblanks when 60 is out of reach | refrender, vi_tune, runtime | `frame_cap_hz`, `vsync`, `max_frame_latency`; objective `cadence_lock` |
| 1.4 | No shader compilation on the render thread | runtime, refrender, vi_tune | `pso_cache`; PSO compiles counted in every run |
| 1.5 | Never assume a wave lane count | Track B | none |
| 1.6 | Size groupshared memory explicitly | Track B | none |
| 1.7 | Write-only upload heaps on non-coherent UMA | runtime, refrender, Track B | none |
| 1.8 | Enhanced Barriers | refrender, vi_tune, Track B | `barriers` |
| 1.9 | Ship the Agility SDK runtime | runtime | none |
| 1.10 | Re-test the driver shader compiler after updates | Track B | none |
| 1.11 | Judge frame generation by rendered frames and latency | refrender, vi_tune | `frame_gen`, `xell`; objective `smoothness` with a latency limit |
| 1.12 | Async compute and Work Graphs only when measured | advice only | none |
| 2.1 | Frame-critical threads on P-cores, background on LP-E | runtime, refrender, vi_tune | `proc.cpu_sets`, `proc.qos`, `proc.priority`, `proc.memory_priority`, `proc.timer_resolution`, `self_cpu_sets`, `self_qos`, `self_priority` |
| 2.2 | Large working sets on P-cores | runtime (partly), advice | none |
| 2.3 | Sleep, don't spin | runtime, refrender | none |
| 2.4 | Quiet the rest of the machine | vi_tune (opt-in) | `--shape`, `--power-mode` |
| 2.5 | Compile for AVX2, never AVX-512 | build | none |
| 2.6 | Patch AMD-only guest instructions | Track B | none |
| 3.1 | DirectStorage, with streaming threads on LP-E cores | runtime, refrender, vi_tune | `streaming`, `stream_mb_per_s` |
| 4.1 | Record the power state with every number | runtime, vi_tune | none |
| 4.2 | Separate boost from sustained behaviour | vi_tune | `--cooldown`; calibration kernel |
| 4.3 | Energy per frame as an objective | vi_tune | objective `efficiency` |

## 1. GPU (the binding constraint)

### 1.1 Spend memory bandwidth first

**Fact.** 136.5 GB/s theoretical (T), shared with the CPU; the GPU's compute copy reached 94.2 GB/s
of read + write traffic (M). One RGBA16F target at 1920×1200 is 18.4 MB, so a full-screen pass that
reads one and writes one moves 36.9 MB: 0.27 ms at 136.5 GB/s and about 0.39 ms at the measured 94.2
GB/s. Ten such passes take about 3.9 ms, close to a quarter of a 16.7 ms frame (T).

**Do.** Use 4-byte formats (RGBA8, R11G11B10) where precision allows, which halves the traffic; fuse
full-screen passes; avoid redundant clears; profile with PIX timing captures.

**Where.** Advice only, for engine developers. A player's lever for the same cost is internal
resolution (§1.2). The stand-in renderer uses an RGBA16F scene target and an RGBA8 output
(`src/refrender/renderer.cpp`); nothing here measures per-pass bandwidth.

### 1.2 Fewer pixels: internal resolution and XeSS-SR

**Fact (M).** XeSS-SR's optimal input sizes for 1920×1200 output, as `xessGetOptimalInputResolution`
returns them on this driver (`gpu_ext.xess.sr.presets`; the SDK reports the driver as optimal):

| Preset | Input | Scale per axis |
|---|---|---|
| Ultra Performance | 640×400 | 3.0 |
| Performance | 835×522 | 2.3 |
| Balanced | 960×600 | 2.0 |
| Quality | 1130×706 | 1.7 |
| Ultra Quality | 1280×800 | 1.5 |
| Ultra Quality Plus | 1477×924 | 1.3 |
| AA (native) | 1920×1200 | 1.0 |

At Performance the GPU shades 435,870 pixels per frame instead of 2,304,000, 5.3× fewer (T), and
every per-pixel cost in §1.1 shrinks by the same factor; the upscaler's own cost on this GPU is not
measured yet.

**Do.** Treat the preset as a measurement question, not a rule of thumb: image quality and
frame-time gain trade differently per game.

**Where.** **refrender** and **vi_tune**: knobs `upscaler` (`native`, `xess_sr`), `xess_quality` and
`render_scale` (for the native upscaler). For a game, `vi_tune learn <game>` proposes the game's own
settings as knobs in `config/games/<id>.local.json` (git-ignored), and the same sweep then applies.
For example, this prints the plan for a one-knob sweep without applying anything (it reported 2
candidates × 7 paired blocks, about 67 minutes):

```bash
build/release/bin/vi_tune.exe plan refrender --plan ofat --knob render_scale=0.5,0.75,1.0
```

`vi_tune sweep` takes the same arguments and runs it; the renderer opens a borderless window on the
primary display, so run it when the laptop can be left alone.

### 1.3 Lock 30 fps to two vblanks when 60 is out of reach

**Fact.** GTA VI targets 30 fps on the consoles (S, KNOWLEDGE_INDEX §6.1); the panel runs at 60 Hz
(M). In the vsync phase of the frame-pacing probe (a trivial workload, 600 frames) the display
interval had a median of 16.666 ms with 5 repeated-vblank gaps (M, `gpu_ext.frame_pacing.phases`).
DWM timing reads 100 Hz on this setup (M), so the refresh period must come from the display mode or
DXGI frame statistics, never from DWM.

**Do.** For content that cannot hold 60 fps, present every second vblank (exactly 33.3 ms per frame)
instead of letting the rate wander between 30 and 60. Use a flip-model swap chain with the
frame-latency waitable object and `SetMaximumFrameLatency(1)`; allow tearing only for uncapped runs;
cap the frame rate without busy-waiting (§2.3).

**Where.** **vi_tune** objective `cadence_lock`: the fraction of display intervals not within ±0.5
vblank of two vblanks, with the vblank period from DXGI `SyncQPCTime` deltas or the display mode
(`src/tune/include/vi/tune/scoring.h`). **refrender** knobs `frame_cap_hz` (high-resolution waitable
timer, no spin), `vsync` and `max_frame_latency` (1–3, default 1); with `xell=on` the cap is handed
to XeLL's sleep mode instead. **runtime**: the frame-pacing harness `src/gpu_ext/frame_pacing.cpp`
(FLIP_DISCARD, 3 buffers, waitable object, maximum latency 1).

### 1.4 No shader compilation on the render thread

**Fact.** A pipeline-state object (PSO) compiled in the middle of a frame shows up as a hitch.
PresentMon v2.6.x reports D3D12 PSO compilations from ETW (KNOWLEDGE_INDEX §5.15), and the capture
library keeps that count per frame (`FrameRecord::pso_compile_count`).

**Do.** Build every PSO at load time from a persistent pipeline library keyed by the shader bytecode
and the full pipeline description, invalidate it when the driver or runtime changes, and compile on
P-core workers. Whether compilation is slower on the LP-E cores, which have no L3, is (unverified):
it has not been measured here.

**Where.** **runtime** `vi::gpu::PsoCache` (`src/gpu/include/vi/gpu/pso_cache.h`): an
`ID3D12PipelineLibrary` whose key hashes the bytecode, every description field and the root
signature; the file header holds the PCI IDs, the driver version, the `D3D12Core.dll` version and
the SDK version, and any mismatch rebuilds the cache. The probe's self-test shows one miss on first
open and one hit on the second (`gpu.pso_cache_selftest`, M). **refrender** knob `pso_cache` (`on`,
`off`, `cold`; `cold` deletes the library and salts the shader so driver and OS caches miss too).
**vi_tune** reports the PSO compile count of every run.

### 1.5 Never assume a wave lane count

**Fact (M).** The driver reports WaveLaneCountMin 16 and WaveLaneCountMax 32 (`gpu.caps`).
`[WaveSize(32)]` (SM 6.6) is accepted and honoured, and without the attribute the driver chose
wave32 for 64-thread groups, but D3D does not promise that (`hw_probe --only phase1`, 2026-12-10,
`docs/PHASE1_DESIGN.md` wave-2 notes; not in the committed profile).

**Do.** Code that depends on the lane count (ballots, lane reads, wave reductions, anything ported
from a 32- or 64-wide console wave) declares `[WaveSize(32)]` or reads `WaveGetLaneCount()`. Never
derive a wave index from `SV_GroupIndex / WaveGetLaneCount()`; HLSL proposal 0048 says that is not
guaranteed (KNOWLEDGE_INDEX §7).

**Where.** **Track B**: the RDNA2 → HLSL emitter writes `[WaveSize(32)]` on every kernel and takes
each wave's index from a groupshared counter (`src/gpu_xlat/include/vi/gpu_xlat/hlsl_emitter.h`);
`test_gpu_wavesize_pso` checks for 32 lanes; `hw_probe --only phase1` re-measures. Whether forcing
wave32 raises register pressure enough to spill on Xe2 is (unverified) (research open question,
`docs/research/PHASE1_RESEARCH_DIGEST.md`).

### 1.6 Size groupshared memory explicitly

**Fact (M).** `D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS` reports 49,152 bytes per compute group.
With `cs_6_10` and `[GroupSharedLimit]`, round trips at 40,960 and 49,152 bytes work and 65,536
bytes is rejected at PSO creation with `E_INVALIDARG` (`hw_probe --only phase1`, 2026-12-10,
`docs/PHASE1_DESIGN.md` wave-0 and wave-2 notes; not in the committed profile). Without the
attribute HLSL validation keeps the old 32 KB limit (HLSL proposal 0049, KNOWLEDGE_INDEX §7).
64-bit atomics on groupshared memory are not supported (`AtomicInt64OnGroupSharedSupported` =
false, `gpu.caps`).

**Do.** Stay within 32 KiB unless SM 6.10 is available; above that, declare the size with
`[GroupSharedLimit]` and check the device limit first; avoid 64-bit atomics on groupshared memory.

**Where.** **Track B**: the emitter compiles `cs_6_6` up to 32 KiB (its own bookkeeping takes 16
bytes of that), switches to `cs_6_10` with `[GroupSharedLimit]` above, and refuses kernels beyond
the device limit or with 64-bit LDS atomics (`test_hlsl_refusals`).

### 1.7 Write-only upload heaps on non-coherent UMA

**Fact (M).** UMA = 1 but CacheCoherentUMA = 0, and GPU upload heaps are supported. The probe's
chosen strategy is `gpu_upload_heap`: CPU writes go to write-combined pages, with the rule
"write-only: never read CPU-write mappings (uncached WC); use readback heaps for CPU reads"
(`gpu.uma_strategy`).

**Do.** Put CPU-written, GPU-read data in `D3D12_HEAP_TYPE_GPU_UPLOAD`, write it sequentially and
once, in whole cache lines, and never read it back on the CPU; CPU reads go through readback heaps.

**Where.** **runtime** `vi::gpu::UmaAllocator` and `vi::gpu::FrameRing`
(`src/gpu/include/vi/gpu/uma_allocator.h`). **refrender** keeps per-frame instances and constants in
a `FrameRing` and copies the instance array in one sequential pass. **Track B** dispatch puts kernel
arguments and inputs in the upload heap and reads results through a readback buffer
(`src/gpu_xlat/include/vi/gpu_xlat/dispatch.h`).

### 1.8 Enhanced Barriers

**Fact.** Enhanced Barriers are supported (M) and are the closest D3D12 analogue to the console's
`ACQUIRE_MEM`/`RELEASE_MEM` cache model (KNOWLEDGE_INDEX §5.13). D3D defines only group and device
memory scopes, with no wave scope, and a group-sync barrier is legal only in group-uniform control
flow (DirectX-Specs, KNOWLEDGE_INDEX §7).

**Do.** Use Enhanced Barriers for exact synchronisation, access and layout transitions. When
translating console shaders, insert a group sync where the original relied on ordering inside one
wave.

**Where.** **refrender** and **vi_tune**: knob `barriers` (`enhanced`, the default, or `legacy`;
`src/refrender/barriers.cpp`), so a sweep can measure the difference. **Track B**: one group-uniform
scheduling loop holds the only group sync, plus LDS sync points; ordering of global (UAV) memory
inside one wave is not handled (`docs/PHASE1_DESIGN.md` wave-3/4 notes).

### 1.9 Ship the Agility SDK runtime

**Fact (M).** On the same mainline driver, the OS D3D12 runtime reports Shader Model 6.8
(KNOWLEDGE_INDEX §6.3), while the Agility SDK 1.621 `D3D12Core.dll` loaded next to the executable
reports 6.10 and runs `cs_6_10` kernels (`gpu.shader_model_verification`).

**Do.** Ship the Agility SDK next to the executable to get SM 6.10 on this driver. Of the SM 6.10
features only variable groupshared memory is verified here (§1.6); group wave index and LinAlg are
not tested.

**Where.** **runtime**: every D3D12 executable here exports its SDK version with
`VI_D3D12_AGILITY_SDK_EXPORTS()` and gets `D3D12\D3D12Core.dll` copied next to it
(`vi_copy_runtime_dlls`, `cmake/ViDeps.cmake`). For a game this is advice only: the game decides
which runtime it ships.

### 1.10 Re-test the driver shader compiler after updates

**Fact (M).** Arc driver 32.0.101.8860 miscompiles one pattern: two loop-carried variables that
receive the same value are merged, at DXC `-O1` to `-O3` and also at `-Od` under GPU-based
validation, while the DXIL itself is correct (`docs/PHASE1_DESIGN.md` wave-3/4 notes).

**Do.** When generated shaders disagree with a reference, suspect the driver's compiler as well as
your own code, and keep a bit-exact reference to tell the two apart.

**Where.** **Track B** works around it by salting every loop-carried write with a root constant that
is always zero (`hlsl_emitter.h`); the interpreter is the bit-exact reference. The re-test command
for a new driver is in `RUNBOOK.md` ("Driver updates").

### 1.11 Judge frame generation by rendered frames and latency

**Fact.** XeSS-FG (libxess_fg 1.3.1) reports up to 3 generated frames per rendered frame on this GPU
(M, `gpu_ext.xess.fg`); frame generation requires XeLL (S, KNOWLEDGE_INDEX §6.7). Generated frames
raise displayed-frame statistics by construction.

**Do.** Compare frame-generation settings by the rendered-frame (app) cadence and by display
latency, never by displayed frames per second.

**Where.** **refrender**: `frame_gen=on` requires `xell=on` (otherwise the settings are rejected).
**vi_tune**: the `smoothness` objective maximises the app-cadence 1 % low and, when frame-generation
or frame-latency knobs vary, rejects candidates whose DisplayLatency p99 exceeds a limit (default
four refresh periods, `--latency-limit-ms` to change it).

### 1.12 Async compute and Work Graphs only when measured

**Fact.** Eight Xe2 cores share one power budget with the CPU (S). The driver reports Work Graphs
tier 1.0 (M), but no Microsoft or Intel document covers Intel support (KNOWLEDGE_INDEX §6.3).

**Do.** Use a second queue only where a measurement shows real overlap; do not depend on Work Graphs
without a benchmark.

**Where.** Advice only. refrender submits its rendering on one direct queue (its DirectStorage
streamer checks data on a private copy queue), and no code here uses Work Graphs.

## 2. CPU

### 2.1 Frame-critical threads on P-cores, background on LP-E

**Fact.** P-cores have EfficiencyClass 1 (CPU sets 256–259), LP-E cores EfficiencyClass 0 (260–263)
(M). One-way core-to-core latency is 118 ns between P-cores, 190 ns between a P-core and an LP-E
core and 50 ns between LP-E cores (M). CPU sets are soft affinity that the OS may override (S,
KNOWLEDGE_INDEX §6.10). Microsoft's hybrid-CPU guidance is to let critical threads float across
three or more cores and to restrict them to P-cores only when there are at least three
(KNOWLEDGE_INDEX §5.14).

**Do.** Put the main, render-submit, audio and other frame-critical threads on the P-core CPU sets
with HighQoS, floating across the P-cores rather than pinned to one; put streaming, decompression,
telemetry and logging on the LP-E CPU sets with EcoQoS. Keep threads that exchange data often in one
cluster.

**Where.** **runtime** `vi::runtime::JobSystem` (`src/runtime/include/vi/runtime/job_system.h`): a
performance pool of P-core-count − 1 workers on the P-core CPU sets with HighQoS, one P-core left
for the main thread, and a background pool on the LP-E cores with EcoQoS;
`src/runtime/include/vi/runtime/thread_policy.h` sets CPU sets, QoS and MMCSS and uses hard pinning
only for probes. **refrender**'s simulation jobs set no per-thread policy on purpose, so
process-level settings decide placement as they would for a game; its knobs `self_cpu_sets`,
`self_qos` and `self_priority` set its own process policy. **vi_tune** process knobs:
`--proc cpu_sets=p|e|all|unset`, `priority=normal|above_normal|high`, `qos=system|high|eco`,
`timer_resolution=system_managed|always_honor|allow_ignore` and `memory_priority=0..5`, which a
sweep varies as `--knob proc.<name>=...`. On a title with kernel anti-cheat only the process default
CPU sets can be changed: procctl caps such titles at access tier T2, and priority, QoS, timer
resolution and memory priority need `PROCESS_SET_INFORMATION`, which that tier excludes
(`src/procctl/include/vi/procctl/procctl.h`).

### 2.2 Large working sets on P-cores

**Fact (M).** Only the P-cores reach the 12 MiB L3; the LP-E cores' last-level cache is their shared
4 MiB L2. Dependent-load latency (random pointer chase, 4 KiB pages, so TLB misses are included;
`cpu.bench.classes`):

| Working set | P-core | LP-E core |
|---|---|---|
| 16 KiB | 2.9 ns | 1.6 ns |
| 256 KiB | 9.1 ns | 10.7 ns |
| 2 MiB | 14.2 ns | 85.4 ns |
| 8 MiB | 157.5 ns | 151.0 ns |
| 32 MiB | 162.1 ns | 195.6 ns |
| 256 MiB | 253.7 ns | 333.0 ns |

From 8 MiB up both classes pay more than 150 ns, so this probe does not isolate the L3's benefit;
whether page-walk cost explains that is (unverified).

**Do.** Run large-working-set work (physics broadphase, animation, PSO compilation, analysis of big
binaries) on P-cores and keep LP-E work to small or streaming working sets.

**Where.** **runtime**: normal-priority jobs never run on the LP-E pool unless submitted with
`JobFlags::AllowEfficiencySpill`. Otherwise advice only.

### 2.3 Sleep, don't spin

**Fact.** CPU, GPU and NPU share one 17–37 W budget (S), so a CPU core that busy-waits draws power
the GPU could use; how much this costs here is not measured.

**Do.** Wait on a high-resolution waitable timer or on an event, and keep any final spin short.

**Where.** **runtime** `vi::runtime::precise_sleep` and `PreciseSleeper` (`thread_policy.h`):
`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` with a default 250 µs QPC spin at the end. **refrender**'s
`frame_cap_hz` calls it with no spin at all. The telemetry sampler paces itself with the same kind
of timer, and the job system's `wait()` spins briefly, yields and then sleeps on `WaitOnAddress`.

### 2.4 Quiet the rest of the machine

**Fact.** The committed profile was taken at 95 % memory load (M), and the owner's work applications
usually stay open (`STATE.md`). Background processes compete for the same P-cores, L3 and power
budget.

**Do.** While measuring or playing, move other processes to EcoQoS on the LP-E cores; never touch
system, input or anti-cheat processes.

**Where.** **vi_tune** `--shape` (off by default, with a dry-run diff first) moves the user's other
processes to EcoQoS and the LP-E CPU sets, optionally to below-normal priority and low memory
priority; every change is journaled before it is made and can be undone with `vi_tune recover`
(`src/procctl/include/vi/procctl/shaper.h`).
`--power-mode best_efficiency|balanced|best_performance` is opt-in in the same way.

### 2.5 Compile for AVX2, never AVX-512

**Fact (M).** AVX2, FMA and AVX-VNNI are present; AVX-512 is not.

**Do.** Build with `/arch:AVX2`; use AVX-VNNI for int8 dot products where they matter; never emit
AVX-512.

**Where.** Build: `/arch:AVX2` for every target (root `CMakeLists.txt`). AVX-VNNI is only detected
here (`src/runtime/cpuid.cpp`), not used for computation.

### 2.6 Patch AMD-only guest instructions

**Fact.** SSE4a `EXTRQ`/`INSERTQ` raise an illegal-instruction fault on this CPU (M, KNOWLEDGE_INDEX
§6.2), and a console binary also assumes the console's CPUID answers and time-stamp counter.

**Do.** Replace AMD-only instructions with Intel-compatible sequences that give the same results,
answer CPUID from a guest-consistent table and rebase RDTSC.

**Where.** **Track B** `src/recompiler/include/vi/recomp/patcher.h`: `EXTRQ`/`INSERTQ` through
`PEXT`/`PDEP` (with a trap-and-emulate fallback), `RCP`/`RSQRT` replaced by deterministic IEEE
results, `MOVNTSD`/`MOVNTSS` rewritten as plain stores, CPUID answered from a table, RDTSC/RDTSCP
computed as a guest base plus a scaled host delta; 20 replacement classes matched the originals on
1,000 random CPU states each with 0 mismatches (`STATE.md`, wave 1). `vi_isa_bridge` loads a PE32+
guest and applies the patches.

## 3. Storage and streaming

### 3.1 DirectStorage, with streaming threads on LP-E cores

**Fact (M, `gpu_ext.directstorage`).** DirectStorage 1.4 runs here. GDeflate GPU decompression uses
the driver's optimised path (`GPU_OPTIMIZED`), while Zstd GPU decompression runs on DirectStorage's
built-in fallback compute shader (`GPU_FALLBACK`); both round trips were byte-exact. Reading a 256
MiB file in 16 MiB requests ran at 1.73 GB/s into memory and 1.53 GB/s into a GPU buffer (mean of
three, enqueue to fence; informational, not a quiet machine). BypassIO needs the inbox
`stornvme.sys` driver (S, KNOWLEDGE_INDEX §6.6); whether it is active here is (unverified).

**Do.** Which codec is faster for a real asset set is not measured here; the probe only shows that
GDeflate has a driver-optimised GPU path on this driver and Zstd does not. Keep streaming and
decompression threads on the LP-E cores with EcoQoS so they take neither P-core time nor L3.

**Where.** **runtime**: `src/gpu_ext/dstorage_probe.cpp` (codec round trips, throughput).
**refrender** and **vi_tune**: knobs `streaming` (`off`, `on`) and `stream_mb_per_s` (0–2000) stream
uncompressed 4 MiB blocks into GPU buffers, verify every byte, and run the streaming thread on the
LP-E cores with EcoQoS (`src/refrender/features/dstorage_streamer.cpp`), so a sweep can measure what
a given streaming rate costs in frame time. GPU decompression is not used by refrender.

## 4. Power and thermals

### 4.1 Record the power state with every number

**Fact (M).** The profile records the power source, power scheme and effective power mode: on
2026-12-09 it was AC, the Balanced scheme with the "best performance" overlay, effective mode
maximum performance. The telemetry library records the power source, battery state, HAGS, displays
and OS build for every run.

**Do.** Measure on AC with a fixed power mode, and on battery separately; never mix the two in one
comparison.

**Where.** **runtime**: `hw_probe` (`cpu.power`, `host_environment.power`) and the telemetry
environment fingerprint (`src/telemetry/environment.cpp`). **vi_tune** keeps that fingerprint with
each run and changes the power mode only when asked (`--power-mode`).

### 4.2 Separate boost from sustained behaviour

**Fact.** The 258V can turbo to 37 W against a 17 W base (S); how long this chassis sustains boost
is (unverified).

**Do.** Compare early and late parts of long runs and report sustained numbers.

**Where.** **vi_tune**: between runs it waits until the 10-second mean package power is within 1 W
of the idle baseline (at most 120 s; `--cooldown` sets the cap), runs a fixed integer calibration
kernel on a P-core before each run, and flags drift when the objective or the calibration time
correlates with run order (Spearman |ρ| > 0.5) (`src/tune/include/vi/tune/sweep.h`, `report.h`).

### 4.3 Energy per frame as an objective

**Fact (M).** Package energy comes from Windows EMI without administrator rights; IGCL exposes 0
power domains and 0 temperature sensors on this machine (`docs/PHASE1_DESIGN.md` wave-1 notes).

**Do.** When battery life matters, compare settings by energy per rendered frame, not by frame rate
alone.

**Where.** **vi_tune** objective `efficiency` (app frames per second per package watt); every run
also reports average package watts and joules per app frame (`scoring.h`).

## 5. Measurement discipline

- **Metrics.** Median and p99 frame intervals for app and display cadence, 1 % and 0.1 % lows
  (printed as "insufficient" unless at least 20 frames fall in the tail), hitch rate (display
  intervals longer than 1.5× the run's median), DisplayLatency p99, dropped frames, a bound class
  (GPU, CPU or sync limited, or mixed), PSO compiles, package watts and joules per frame
  (`src/tune/include/vi/tune/scoring.h`, `src/core/include/vi/core/frame_stats.h`). Never an average
  alone.
- **Statistics.** Runs are compared in paired blocks with an exact sign-flip test, a Hodges–Lehmann
  shift with an exact confidence interval and Holm correction across candidates; when the manifest
  defines a null workload (refrender's does), one null run records the noise floor. Two or three
  candidates need at least 7 blocks and up to six need at least 8, or no result can reach
  α = 0.05; `vi_tune plan` prints this check.
- **Fixed work.** refrender renders a fixed number of frames, and the measured window is selected by
  PresentMon frame id, never padded (`config/games/refrender.json`, `benchmark.window`).
- **Conditions.** AC power, a fixed power mode and a quiet machine; a run taken with other
  applications open is labelled not quiet and is not published as a result (`STATE.md`).
- **Where results go.** A sweep writes `report.json`, `report.md` and `results.csv` into its output
  directory (`vi_tune report <dir>` regenerates them); campaign results go to `docs/measurements/`
  (format: `docs/measurements/README.md`). `STATE.md` records project status and is frozen once the
  project is parked; it does not collect measurements.
- **Other tools.** PIX for GPU timing and the PresentMon console are optional and not installed
  (`STATE.md`, owner actions); Intel VTune is not used in this repository.
