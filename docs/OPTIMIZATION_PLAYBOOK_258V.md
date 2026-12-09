# Optimization playbook — Core Ultra 7 258V + Arc 140V (single target)

Rules: every tactic names the **fact** it exploits and **where it is implemented or measured**.
Numbers marked (M) are measured on this machine (`config/hardware_profile.json`); (S) are vendor
specs; (T) are theoretical derivations. Re-measure after driver/BIOS/OS updates.

## 0. The envelope

| Resource | Value | Source |
|---|---|---|
| CPU | 4× Lion Cove P (≤4.8 GHz, 2.5 MB L2 each, 12 MB L3 shared by P only) + 4× Skymont LP-E (≤3.7 GHz, 4 MB shared L2, **no L3**) | (S) Intel ARK / Tech Tour; topology (M) |
| ISA ceiling | AVX2, FMA, AVX-VNNI, AVX-IFMA, SHA/SHA512, VAES, GFNI; **no AVX-512/AMX/AVX10; no SSE4a** | (M) CPUID + execution |
| SoC power | 17 W base, 37 W max turbo, 8 W min assured — **shared by CPU+GPU+NPU** | (S) ARK |
| GPU | 8 Xe2 cores, 1024 FP32 lanes, 1.95 GHz → ~3.99 TFLOPS FP32; 64 XMX → 64 INT8 TOPS; 8 RT units; 8 MB GPU L2 | (S)/(T) |
| Memory | LPDDR5X-8533, 128-bit → ~136.5 GB/s theoretical, shared; 8 MB memory-side cache | (S)/(T); measured copy BW in hw_probe (M) |
| D3D12 | FL 12_2, UMA=1, CacheCoherentUMA=0, GPU upload heaps=1, SM 6.8 (OS runtime), RT 1.1, mesh 1, EB=1 | (M) |
| Display | 1920×1200 @ 60 Hz | (M) |

## 1. GPU-side (the binding constraint)

1. **Bandwidth first.** At ~136 GB/s shared with the CPU, every full-screen pass at 1920×1200
   RGBA16F (~18.4 MB/read or write) costs ~0.27 ms of *peak* bandwidth; real efficiency is lower.
   Prefer R11G11B10/RGBA8 where precision allows, fuse passes, keep render targets compressed,
   and avoid redundant clears. Measure with PIX timing captures.
2. **Internal resolution + XeSS-SR (XMX path).** Query `xessGetOptimalInputResolution` per preset
   for 1920×1200 output (`src/gpu_ext` probe records the real values). Start at "Performance"/
   "Balanced" for console-class workloads.
3. **Frame cadence 30 fps on 60 Hz** for console-tuned content: exact 2:1 pacing, waitable swap
   chain with `SetMaximumFrameLatency(1)`, flip model, tearing only when uncapped (frame-pacing
   harness in `src/gpu_ext`).
4. **Zero shader stutter:** all PSOs built offline / at load (`src/gpu/pso_cache`:
   `ID3D12PipelineLibrary` keyed by bytecode+desc hash, invalidated on driver/runtime version
   change). Never compile on the render thread. Compile PSOs on P-core workers at load, never on
   LP-E (no L3 → compile throughput collapses).
5. **Wave size:** Xe2 runs SIMD16/SIMD32 (WaveLaneCountMin/Max reported 16–32). Console shaders
   assume Wave64/Wave32 RDNA semantics — translated shaders must not assume a lane count; use
   `WaveGetLaneCount()` and SM 6.6 `[WaveSize]` only after measuring.
6. **UMA without coherency:** CPU writes to GPU-visible memory go through **write-combined**
   pages (GPU upload heap). Write sequentially, never read back on CPU, batch writes into whole
   cache lines. Readback uses dedicated READBACK heaps only.
7. **Barriers:** Enhanced Barriers are supported — use them for precise sync/access/layout (the
   closest D3D12 analogue to console ACQUIRE/RELEASE_MEM cache-control semantics).
8. **Async compute:** only where it measurably overlaps; with 8 Xe cores and a shared power budget,
   parallel queues often just split the same limited resources.

## 2. CPU-side

1. **Thread classes** (`src/runtime/thread_policy`, `job_system`):
   * main / render-submit / audio-mix / guest-critical → P-core CPU sets, HighQoS; let critical
     threads float across ≥3 P-cores rather than hard pinning (Microsoft 2026 hybrid guidance).
   * job workers: P-pool = P-cores − 1 (one P-core left for the main thread).
   * streaming, decompression, telemetry, logging → LP-E CPU sets + EcoQoS.
2. **Cache locality:** LP-E cores cannot use the 12 MB L3 → keep large-working-set work
   (physics broadphase, animation, PSO compilation, CFG analysis of big binaries) on P-cores.
   hw_probe's pointer-chase table quantifies the cliff per working-set size.
3. **No spin-waiting:** busy loops burn the shared 17–37 W budget and lower GPU clocks. Use
   `CREATE_WAITABLE_TIMER_HIGH_RESOLUTION` + short spin tail (`precise_sleep`).
4. **Codegen:** `/arch:AVX2` globally (verified ceiling); AVX-VNNI for int8 dot products where
   relevant. Never emit AVX-512.
5. **Guest code hazards:** EXTRQ/INSERTQ (SSE4a) must be patched or trapped; `CPUID` virtualized
   to a guest-consistent view; `RDTSC` rebased (host TSC frequency differs from guest).

## 3. I/O

1. **DirectStorage 1.4** with GPU decompression (GDeflate; Zstd GPU path with automatic CPU
   fallback) — measured throughput recorded by the probe. NVMe Gen4 SSD; BypassIO only with the
   inbox `stornvme.sys` driver.
2. Keep decompression off P-cores when the GPU path is unavailable: LP-E + EcoQoS.

## 4. Power & thermals

1. Measure on **AC power, "Best performance" power mode** and on battery separately; record
   both (hw_probe records AC/battery and the active power scheme).
2. Watch the first 60 s vs sustained: Lunar Lake boosts then settles to sustained limits; report
   sustained numbers (5-minute frame-time captures via PresentMon for any real workload).

## 5. Measurement discipline

* Frame-time metrics: p50 / p99 / p99.9 / max, 1% and 0.1% lows — never averages alone.
* Tools: PIX (GPU timing), PresentMon (present/display timing, PSO-compile ETW events), VTune
  (CPU hotspots, hybrid-core placement), `hw_probe` microbenchmarks for regressions.
* Every optimization lands with before/after numbers in `STATE.md`.
