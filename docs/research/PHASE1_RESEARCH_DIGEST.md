# Phase 1 research digest (6 of 6 topics)

Source: workflow run `wf_eff1ac98-39a`. Full findings with sources and confidence levels (197 findings): `docs/research/2026-12-09_phase1_research.json`.
The design built on this research: `docs/PHASE1_DESIGN.md` (machine-readable: `docs/research/2026-12-09_phase1_design.json`).

> **Editor's note (2026-12-11).** Historical research record of studious-palm-tree's Phase 1,
> written 2026-12-09 under the working title VI-NATIVE (the design and research JSON keep the old
> names). The recommendations were inputs to the design, not a description of what was built:
> component names and paths differ (as built: `src/capture`, `src/telemetry`, `src/procctl`,
> `src/tune`, `src/gpu_xlat`, `src/isa_bridge`; the repository layout is in `README.md`). Status
> statements below that later work has answered:
>
> - Performance Log Users: the owner's account was added on 2026-12-10 (OA-4); live capture runs
>   unelevated.
> - PresentMon pin: release v2.6.1, not the dev HEAD 02aa0982 (OA-2).
> - `config/hardware_profile.json` exists (generated 2026-12-09; WaveLaneCountMin/Max 16/32). Wave 2
>   measured by execution: `[WaveSize(32)]` honoured, groupshared limit 49,152 bytes,
>   `-denorm preserve` keeps and `-denorm ftz` flushes all 7 f32 denormal test cases.
> - No LLVM source build: the gfx1030 corpus is compiled with WSL clang-18 (no ld.lld-18, so the
>   objects are ET_REL).
> - AMD ISA XML licence, read in wave 0: MIT, "AMD Public Use".
> - GPL policy: no conflict any more; GPL projects are read for ideas only and never copied
>   (`CLAUDE.md`, `docs/SCOPE_AND_LEGAL.md`).
> - HAGS is enabled and three displays are attached (wave 1).
>
> Other statements were not re-checked for this note; the current open questions and campaign
> measurements are in `STATE.md`.

## External frame-time capture for vi_tune (Track A) using PresentMon's PresentData ETW library, with a DXGI/in-process fallback for the Track B3 stand-in renderer

**Recommendation.** Build vi_capture from a vendored PresentData plus the PresentMon metrics library. Run it without elevation (Performance Log Users), never inject into the game, and test correctness offline against PresentMon's gold ETLs. Do not use PresentMonAPI2: it needs an installed service. Do not add_subdirectory() the PresentMon root: it needs vcpkg, the static CRT and its own toolchain setup.

1. Vendoring
- Run security/audit_repo.py on GameTechDev__PresentMon, then promote it.
- Pin commit 02aa0982, or re-clone the v2.6.1 tag if the owner wants a released baseline.
- Add cmake/ViPresentData.cmake. At configure time it copies the following into ${CMAKE_BINARY_DIR}/pm_subset/ with the same relative layout, and checks the copies against a SHA-256 manifest (config/pm_subset.lock.json):
  - PresentData/*.{cpp,hpp,h} and PresentData/ETW/*
  - IntelPresentMon/CommonUtilities/mc/* (minus FrameMetricsMemberMap.h)
  - verbatim small headers: Hash.{h,cpp}, Meta.h, SampleStatistics.h, Qpc.{h,cpp}, Math.h, cnr/FixedVector.h, win/WinAPI.h
  - LICENSE.txt
- In the same copy step, overlay shims from src/capture/pm_shim/IntelPresentMon/CommonUtilities/:
  - log/Log.h: pmlog_* macros as a fluent no-op, or forwarding to vi::log, with templated watch/note/hr and no cereal
  - Exception.h: a minimal Except<T> and ReportException without the PresentMonAPI.h include
  - str/String.h: ToNarrow
  - PrecisionWaiter.h/.cpp: trivial; it is only used for ETL pacing
- The overlay must happen inside the staged tree because PresentData uses relative quoted includes, which an /I path cannot override.
- Create STATIC targets vi_pm_presentdata (8 TUs) and vi_pm_metrics (12 TUs):
  - Do not link vi_build_flags, to avoid redefining _WIN32_WINNT. Use private defines _WIN32_WINNT=0x0601, NTDDI_VERSION=0x06010000, WIN32_LEAN_AND_MEAN, UNICODE, _UNICODE.
  - Use /W4 /permissive- /EHsc, the dynamic CRT, and C++23.
  - Expose the include directories as SYSTEM and link advapi32 and tdh.
- Guard the whole thing behind -DVI_BUILD_CAPTURE=ON.

2. Library layout
src/capture with public header vi/capture/capture.h:
- `enum class CapturePrivilege { Elevated, PerfLogUsers, None }` and `probe_capture_privilege()`. It uses CheckTokenMembership against S-1-5-32-559 and TokenElevation, and reports exactly what the owner must do.
- `struct CaptureConfig`:
  - target_pid, session_name: default L"VI-Capture-<ownpid>"
  - etl_in: if set, run offline replay
  - track_display=true, track_gpu=true, track_frame_type=true, track_app_timing=true, track_pso=true
  - ring_size=4096, deferral_s=2
- `struct FrameRecord`: a flattened pmon::util::metrics::FrameMetrics plus QPC stamps, frame_type, present_mode, swapchain and is_dropped.
- `class EtwPresentCapture` with start(), add_target_pid(), poll(std::vector<FrameRecord>&), stop(), and health() (QueryEtwStatus plus overflowed presents).

3. Threading
- Thread 1: ProcessTrace.
- Thread 2: every 50 to 100 ms, call DequeuePresentEvents, then FrameData::CopyFrameData, then a UnifiedSwapChain::ProcessPresent instance per (pid, swapchain).
- Pin both threads to the LP-E CPU set (logical 4-7) through the existing vi_runtime thread_policy, at normal priority, not TIME_CRITICAL and not EcoQoS.
- Reasoning: LP-E has no L3, so capture work does not evict the game's 12 MB P-core L3, and it stays off the P-cores that the shared 17-37 W budget favours. EcoQoS risks buffer loss.
- Treat any EventsLost, BuffersLost or overflowed present as an invalid run.

4. Target handling and session hygiene
- vi_tune launches the target with CreateProcess and filters by its PID.
- For games started through a launcher, discover the child by exe name (Toolhelp32 polling) and call AddTrackedProcessForFiltering at runtime.
- Detect exit through our own process handle, because Kernel-Process events are unavailable without admin.
- Before start, sweep and stop stale VI-Capture-* sessions (QueryAllTracesW, then StopNamedTraceSession).
- Stop the session from the console-control and atexit handlers.

5. Scoring
- Move compute_frame_time_stats from vi_gpu_ext into vi_core, or re-export it from vi_capture.
- Score per run:
  - app cadence: MsBetweenAppStart over app frames; drives 1% low, 0.1% low and p99
  - display cadence: MsBetweenDisplayChange over displayed frames, which includes FG frames
  - dropped-frame percentage
  - DisplayLatency p50 and p99
  - MsCPUBusy and MsGPUBusy medians, to classify a run as CPU- or GPU-bound
  - PSO-compile count
- Require frame-type tracking, and flag any run where FG is active but no Intel_XEFG frames were seen.

6. Stand-in renderer (Track B3) as ground truth
- Compile Provider/PresentMonProvider.{h,cpp} into the stand-in. Emit Application_* markers and PresentFrameType(Original) for every app frame.
- Also log in-process truth:
  - QPC at simulation start, render-submit and Present
  - D3D12 timestamp queries mapped to QPC with GetClockCalibration
  - DXGI GetFrameStatistics in flip model
  - XeSS-FG xefgSwapChainGetLastPresentStatus().framesPresented
- This lets the ETW capture be cross-checked against in-process data, and lets us observe empirically whether the Intel driver reports XeSS-FG frames.

7. Tests (correctness only)
- tests/unit/capture: replay Tests/Gold/test_case_0..5.etl through vi_capture in offline mode, which needs no privilege. Assert row-for-row equality with the gold CSV columns (MsBetweenPresents, MsCPUBusy, MsGPUBusy, MsBetweenDisplayChange, PresentMode, FrameType, and so on) within 1e-4 ms.
- Unit-test the privilege probe and the shims.
- Real-time capture is an opt-in hw_probe benchmark, not a ctest.

8. Owner action
Choose one, documented in RUNBOOK:
- Least privilege: add the account to Performance Log Users once (compmgmt.msc or net localgroup, as admin), then sign out and back in. Microsoft's security caveat applies.
- Or run vi_tune elevated.
vi_capture never self-elevates.

**Risks.**

- Privilege: the current token is not in Performance Log Users and is a UAC-filtered admin, so real-time capture fails until the owner acts. Adding the account to Performance Log Users is a system configuration change that the owner has to decide; Microsoft notes it exposes sensitive tracing data.
- PresentData's C++ structs are internal, not a stable API. The quarantined HEAD (2.7.0-dev, 02aa0982) is unreleased and changes often (for example FrameType deferral and the 2026 MetricsCalculator rewrite). Pin by hash and re-run the gold tests after every bump.
- Shim correctness: PresentData's relative quoted includes defeat /I-path overrides. If the staging step is skipped, the build silently uses upstream log/Log.h and fails on missing cereal; if a stale copy is staged, the build uses unverified sources. The manifest hash check is required.
- If frame-type tracking is off, or the Intel driver/XeSS-FG does not emit Intel-PresentMon frame-type events (UNVERIFIED on driver 32.0.101.8860), generated frames are counted as app frames. That inflates FPS, corrupts the 1% and 0.1% lows, and makes FG settings look better than they are.
- With Hardware-Accelerated GPU Scheduling, GPU-busy and GPU-latency can be overstated (around 0.5 ms in upstream's example), so sweeps that compare close GPU-bound configurations need repeated runs and should be compared on app cadence, not on GPUBusy alone.
- Measurement perturbation: an ETW consumer with DxgKrnl DMA-packet tracking costs CPU time and power from the shared 17-37 W budget. Overhead on this laptop is unmeasured and should be A/B tested on the stand-in with capture on and off, using in-process truth.
- Session leaks: a crash leaves the real-time session and providers enabled (Microsoft docs). Name collisions return ERROR_ALREADY_EXISTS, and about 64 loggers / 8 sessions per manifest provider can run at once. Concurrent tools such as Intel Graphics Software overlays or Game Bar could compete; whether the Win7 DxgKrnl/Dwm providers PresentData enables are classic providers, where the last session to enable wins, is UNVERIFIED.
- Launcher-started games: without admin there are no Kernel-Process start/stop events, so the PID must be found by polling. Whether OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION) succeeds against anti-cheat-protected game processes is UNVERIFIED, as is whether any anti-cheat reacts to an external ETW consumer (it is non-injecting, but there is no evidence either way).
- DXGI GetFrameStatistics is unreliable with multiple monitors, may lag under Hardware Flip Queue, counts XeSS-FG generated frames, and has never been measured on this panel (no hardware_profile.json yet). Use it only as a cross-check, never as the primary scoring source.
- The gold ETLs are recorded on other hardware and test consumer logic, not 258V behaviour. Matching gold CSVs proves the vendoring is correct, not that capture on Lunar Lake is accurate.
- Upstream inconsistency: frame type 150 (NVIDIA_DLSS) is unmapped in PresentData and hits DebugAssert(false); irrelevant on Intel but present in Debug builds.

**Open questions.**

- Will the owner add the account to Performance Log Users (least privilege) or run vi_tune elevated? Either one is needed before any real-time capture.
- Does driver 32.0.101.8860 with XeSS-FG 3.0.2 emit Intel-PresentMon PresentFrameType or FlipFrameType events (Intel_XEFG = 50) for generated frames on the Arc 140V? This needs an empirical capture of the stand-in with FG on.
- Is Hardware-Accelerated GPU Scheduling enabled on this machine, and is Hardware Flip Queue active for the 1920x1200@60 internal panel? These affect GPUBusy accuracy and GetFrameStatistics latency.
- Pin vendoring to the unreleased HEAD (2.7.0-dev, 02aa0982) or re-clone the v2.6.1 release tag? The quarantine is a shallow HEAD clone.
- What does capture cost on the 258V (CPU time on LP-E cores, package power, and effect on the stand-in's frame-time distribution)? It must be measured before sweep results are trusted.
- Can the gold ETL tests use upstream's exact column parameters (derived from the gold CSV header in GoldEtlCsvTests.cpp) with vi_capture's UnifiedSwapChain path, or does the console's V1/V2 branching (OutputThread.cpp:495-535) also need replicating?
- For the GTA V Enhanced rehearsal: does its launcher or anti-cheat tolerate a concurrent external ETW consumer and Toolhelp32 polling? Unknown; check against the publisher's documentation before running.

_29 sourced findings in the JSON._

## GPU/CPU/power telemetry without admin on Lunar Lake (Core Ultra 7 258V) and Arc 140V: IGCL, PDH, EMI/RAPL, thermal zones, battery. Design for vi_telemetry (Track A, vi_tune).

**Recommendation.** Build vi_telemetry as an out-of-process, no-admin sampler: new component src/telemetry (option VI_BUILD_TELEMETRY, library vi_telemetry, CLI tools/vi_telemetry_probe), with tests via vi_add_test that check correctness, never timing. It has six sources. Every sample stores QueryPerformanceCounter at call time, the source's own timestamp, and RAW cumulative counters (not only rates). Post-processing can then integrate energy and busy time exactly over PresentMon frame windows, which share the same QPC timebase.

(1) EmiSource (CPU/package/GPU-plane power, no admin, verified):
- Open: SetupDiGetClassDevsW(&GUID_DEVICE_ENERGY_METER, nullptr, nullptr, DIGCF_PRESENT|DIGCF_DEVICEINTERFACE), then SetupDiEnumDeviceInterfaces, then SetupDiGetDeviceInterfaceDetailW, then CreateFileW(path, GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr).
- Discover: IOCTL_EMI_GET_VERSION (require EMI_VERSION_V2), then IOCTL_EMI_GET_METADATA_SIZE, then IOCTL_EMI_GET_METADATA. Walk EMI_METADATA_V2.Channels with EMI_CHANNEL_V2_NEXT_CHANNEL, assert EmiMeasurementUnitPicowattHours, and select channels by NAME ("RAPL_Package0_PKG/PP0/PP1/DRAM"), never by index.
- Sample: IOCTL_EMI_GET_MEASUREMENT into EMI_MEASUREMENT_DATA_V2[ChannelCount]. W = ΔAbsoluteEnergy × 3.6e-9 / (ΔAbsoluteTime × 1e-7).
- Cadence: 100 Hz in bench mode (measured ~10 µs per call, ~1.2 ms counter granularity), 10 Hz in monitor mode. Keep the PDH '\Energy Meter(*)' path only as a fallback or cross-check.

(2) IgclSource (GPU clock, GPU energy, busy time, throttle flags, no admin, verified):
- Write our own ~100-line loader. LoadLibraryExW(L"ControlLib.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) only (never the application directory). GetProcAddress for ctlInit, ctlClose, ctlEnumerateDevices, ctlGetDeviceProperties, ctlPowerTelemetryGet, ctlEnumFrequencyDomains, ctlFrequencyGetProperties, ctlFrequencyGetState, ctlEnumEngineGroups, ctlEngineGetProperties, ctlEngineGetActivity, ctlEnumTemperatureSensors and ctlEnumPowerDomains. Do NOT bind ctlPowerTelemetryGetV2: driver 1.2.291.0 does not export it.
- Before init, repeat PresentMon's ControlApiPath version-mismatch check: SetupDiOpenDevRegKey(DIREG_DRV) plus GetFileVersionInfoW.
- Init with ctl_init_args_t{Size=sizeof, AppVersion=CTL_MAKE_VERSION(1,1), flags=CTL_INIT_FLAG_USE_LEVEL_ZERO}.
- Sample ctl_power_telemetry_t{Size=sizeof, Version=1} and read only items with bSupported && type==CTL_DATA_TYPE_DOUBLE:
  - GPU W = ΔgpuEnergyCounter / ΔtimeStamp
  - GPU busy % = ΔglobalActivityCounter / Δt
  - 3D/compute busy % = ΔrenderComputeActivityCounter / Δt; media % from mediaActivityCounter
  - gpuCurrentClockFrequency MHz
  - gpuPowerLimited / gpuTemperatureLimited / gpuCurrentLimited / gpuVoltageLimited / gpuUtilizationLimited
  - plus ctlFrequencyGetState for the GPU and MEDIA domains (request / actual / tdp / efficient, CTL_FREQ_THROTTLE_REASON_FLAG_*), and ctlEngineGetActivity for GT/RENDER/MEDIA.
- Treat the frequency domain max (measured 1950 MHz GPU, 1200 MHz media) as the ceiling. Flag the GPU as 'power-bound' when tdp < request or gpuPowerLimited is set.
- Cadence: 20 Hz (the header's 50 ms contract) on its OWN thread, because the measured p99 call latency is ~26 ms.
- Header: bring intel/drivers.gpu.control-library in through quarantine/ (pinned commit), run security/audit_repo.py, then promote it. Use igcl_api.h only (Intel Software License Agreement, Intel-platform use). Add MSVC static_asserts on the struct sizes; ctypes computed sizeof(ctl_power_telemetry_t)=1024 on x64, to be confirmed with MSVC.

(3) PdhSource (no admin, verified):
- One query via PdhOpenQueryW and PdhAddEnglishCounterW (locale-independent):
  - CPU, per logical processor: '\Processor Information(*)\% Processor Performance', '\Processor Information(*)\Processor Frequency', '\Processor Information(*)\% Processor Utility', '\Processor Information(*)\% Performance Limit', '\Processor Information(*)\Performance Limit Flags', '\Processor Information(*)\Parking Status'. Effective MHz = Processor Frequency × % Processor Performance / 100; 'Actual Frequency' exists on 26340 but may be absent elsewhere.
  - GPU: '\GPU Engine(*)\Utilization Percentage' (all 763 instances cost ~0.9 ms median), read with PdhGetFormattedCounterArrayW(PDH_FMT_DOUBLE). Filter client-side on pid_<targetPID>, luid_0x%08X_0x%08X and engtype_.
  - Memory: '\GPU Process Memory(*)\Shared Usage', '\GPU Process Memory(*)\Local Usage', '\GPU Adapter Memory(*)\Shared Usage'.
  - Thermal flags: '\Thermal Zone Information(*)\% Passive Limit', '\Thermal Zone Information(*)\Throttle Reasons'.
- Take the luid string from DXGI_ADAPTER_DESC1.AdapterLuid (HighPart, LowPart) at runtime; never hard-code 0xFE9E. GPU utilization follows the Task Manager convention: busiest engine, with 3D per process and globally.
- Split CPU into P and LP-E classes with vi::runtime topology EfficiencyClass, not hard-coded LP indices.
- Cadence: 10 Hz, with a priming PdhCollectQueryData at start.

(4) BatterySource (no admin, verified on AC):
- GetSystemPowerStatus for AC/DC, percent and saver flag.
- CallNtPowerInformation(SystemBatteryState) for Rate (mW, signed LONG) and RemainingCapacity.
- Optionally, per battery: IOCTL_BATTERY_QUERY_TAG, then IOCTL_BATTERY_QUERY_INFORMATION(BatteryInformation) to check the BATTERY_CAPACITY_RELATIVE flag and get FullChargedCapacity, then IOCTL_BATTERY_QUERY_STATUS with BATTERY_WAIT_STATUS{Tag, Timeout=0}.
- 1 Hz. On DC, report whole-system W = -Rate/1000 and cross-check with ΔRemainingCapacity over 60 s or more.

(5) PowerModeSource: reuse src/runtime/probe.cpp (PowerRegisterForEffectivePowerModeNotifications V2 + PowerGetActiveScheme), event-driven. A change in AC/DC or power mode during a run marks that run invalid.

(6) An optional D3D12 self-source applies only to the in-tree stand-in renderer (QueryVideoMemoryInfo, timestamp queries).

Temperature is deliberately left out. This machine has no unelevated source: IGCL reports 0 sensors, the ACPI thermal zone reads 0 K, and D3DKMT perf data is all zeros. The UCI route needs elevation, and WinRing0 is banned. vi_telemetry uses throttle proxies instead: IGCL limited flags and throttleReasons, tdp vs request, PDH % Performance Limit and flags, and thermal-zone % Passive Limit.

Threads:
- Each sampler thread is placed on the LP-E class via vi::runtime::set_thread_class(efficiency class) and set to QosLevel::Eco.
- 10 ms cadence uses CreateWaitableTimerExW(..., CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS).
- All rates are computed from the source timestamps, so jitter does not matter.
- Measure and publish the telemetry overhead itself: EMI-only baseline vs full sampler, ΔPKG W.

Per-run outputs for the vi_tune score:
- power: avg/p95 PKG, PP0 and PP1 W, IGCL GPU W, J/frame (ΔPKG energy / presented frames)
- GPU: busy % (render), clock actual/tdp vs 1950 MHz, power-bound fraction
- CPU: effective MHz per class, min % Performance Limit
- platform: battery W (DC only), power mode, AC/DC.

Privilege matrix: everything above needs no admin. Only PresentMon/ETW frame capture needs the owner to add the account to Performance Log Users once. The tool detects this with CheckTokenMembership on S-1-5-32-559 and prints instructions; it never self-elevates or changes groups.

**Risks.**

- IGCL telemetry behaviour is driver-version specific. Driver 32.0.101.8860 (ControlLib 1.2.291.0) exposes no GPU temperature, no power domains and no ctlPowerTelemetryGetV2. Future drivers may add or remove fields or change the 50 ms caching behaviour, so always gate each field on bSupported and record the ControlLib version in every capture.
- IGCL call latency has a heavy tail (measured p99 ~26 ms). Putting it on a frame-critical or shared sampler thread would distort the other cadences.
- RAPL PP1 (0.013-0.044 W) and IGCL gpuEnergyCounter (~0.066 W) disagree at near-idle. Which domain covers what on Lunar Lake (memory on package, LP-E island, media/display engines) is unverified, so neither should be treated as 'GPU power' until cross-validated under controlled load.
- The measured near-idle PKG power (~15.6 W) was taken while the agent and typeperf were running. It is not an idle baseline and must not go into hardware_profile.json as one.
- The observer effect: 100 Hz EMI and 10 Hz PDH sampling (PDH max spikes up to 31 ms) add CPU work and package power on a 17-37 W shared budget (project figure from CLAUDE.md). The telemetry overhead must be measured and subtracted, or at least reported, for every run.
- PDH GPU Engine instances are keyed by PID and LUID. LUIDs differ between adapters (Arc, NPU, Basic Render) and may change across reboots, so resolving the LUID via DXGI at runtime is mandatory. Processes that start or exit during a run change the instance set.
- On DC, the battery Rate is refreshed by firmware (ACPI _BST) at an unknown cadence. It is a coarse, laggy whole-system signal and is unusable on AC (Rate = 0 when not charging).
- Performance Limit Flags bit semantics are inferred from PEP LimitReasons, not documented for the counter. Throttle classification that relies on them could be wrong.
- The IGCL headers are under the proprietary Intel Software License Agreement, not MIT. Vendoring them must go through quarantine, audit and promote and be recorded in config/deps.lock.json. Copying the wrapper's _DEBUG LOAD_LIBRARY_SEARCH_APPLICATION_DIR behaviour would create a DLL-planting hole.
- No CPU or GPU temperature means thermal saturation can only be inferred from throttle proxies and frequency droop. Long sustained runs may be misclassified as power-limited when the cause is thermal.
- Probes were run under a UAC-filtered admin token at medium IL. A true standard-user account is expected to behave the same (the Administrators SID is deny-only), but that was not tested.

**Open questions.**

- Under a fixed GPU load from the stand-in renderer, how do IGCL gpuEnergyCounter W, RAPL PP1 W and (on battery) battery-Rate W minus an idle baseline compare? Which one should vi_tune use as 'GPU power'?
- What are the actual PL1/PL2 and the sustained package-power plateau in each Windows power mode on AC and on battery? IGCL exposes no power domains and MSRs need admin, so this must be inferred empirically from EMI PKG plateaus.
- How often does BATTERY_STATUS.Rate refresh on this Yoga when discharging, and with what granularity (BatteryGranularityInformation)?
- Do IGCL gpu*Limited flags, ctlFrequencyGetState.throttleReasons and PDH Performance Limit Flags actually assert during sustained gaming load and thermal saturation on this chassis? Not observed yet; everything was sampled near idle.
- Does a partial-wildcard PDH path such as '\GPU Engine(pid_<PID>_*)\Utilization Percentage' work and lower the cost compared with the full wildcard plus client-side filtering (~0.9 ms measured)?
- Is LUID 0x00010B89 (nine 3D engines) the Microsoft Basic Render Driver, and is 0x00010C0D the NPU? Confirm via DXGI/DXCore enumeration in hw_probe and record it in hardware_profile.json.
- Will the owner add the account to Performance Log Users (a one-time admin action), or should PresentMon capture run elevated per session? The rest of vi_telemetry needs neither.

_32 sourced findings in the JSON._

## Controlling another process from outside on Windows 11 for game tuning without touching anti-cheat: vi_procctl design (CPU sets, priority, QoS/power throttling, memory priority, Game Mode, GPU scheduling priority, power mode, launch strategy, how BattlEye and EAC treat handles)

**Recommendation.** Build vi_procctl as a new standalone component: src/tune/ with VI_BUILD_TUNE=ON and library vi_tune, containing procctl.{h,cpp}, power_mode.{h,cpp} and proc_watch.{h,cpp}. It reuses vi::runtime topology for CPU set IDs: EfficiencyClass 1 = P = logical 0-3, 0 = LP-E = logical 4-7.

Organizing principle: change everything except the game. Touch the game only with rights an anti-cheat driver cannot strip, according to Microsoft's documentation, and always read back what was actually applied.

TIER 0 – no handle to the game; always safe:
(a) Power mode. Save the current mode with PowerGetUserConfiguredACPowerMode/PowerGetUserConfiguredDCPowerMode, set GUID_POWER_MODE_BEST_PERFORMANCE with PowerSetUserConfiguredACPowerMode for the sweep, and restore it in an RAII destructor and on crash or exit through a persisted journal. Watch overrides such as battery saver or Game Mode with PowerRegisterForEffectivePowerModeNotifications(EFFECTIVE_POWER_MODE_V2), generalising src/runtime/probe.cpp:124. Never call the undocumented PowerSetActiveOverlayScheme. Do not edit PPM overlays with powercfg by default (CLAUDE.md: no OS modification); allow it only as an opt-in experiment with powercfg /export and restore.
(b) Game Mode is detection only. Record EffectivePowerModeGameMode and the GetSystemCpuSetInformation Allocated/AllocatedToTargetProcess flags for the game PID in every run report. Never write undocumented GameBar registry keys.
(c) Background shaping. Apply this to processes owned by the same user that are not the game, not the anti-cheat, not system, and not on an exclusion list. The exclusion list covers BEService*, EasyAntiCheat*, start_protected_game.exe, audiodg, dwm, csrss, PresentMon, the game's own children, and anything that returns ACCESS_DENIED. Examples of targets are browsers, Discord, OneDrive, updaters, and the store launcher once the game is running.
- Apply EcoQoS with SetProcessInformation(ProcessPowerThrottling, ControlMask=StateMask=EXECUTION_SPEED).
- Apply SetProcessDefaultCpuSets to the LP-E IDs.
- Optionally apply BELOW_NORMAL_PRIORITY_CLASS and MEMORY_PRIORITY_LOW.
- Snapshot the original state first (GetPriorityClass, GetProcessDefaultCpuSets, GetProcessInformation) and restore it afterwards.
Hardware reason, to be written as a code comment: this frees the shared 17-37 W SoC budget and the 12 MB L3, which only the P-cores can use, for the game.
(d) Telemetry. Use PresentMon or ETW only, under Performance Log Users. Never use kernel drivers (WinRing0-style MSR/RAPL readers), overlays that hook D3D, or DLLs in the game folder.

TIER 1 – game handle with PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE only, opened, queried and closed straight away (PresentMon pattern): GetPriorityClass, GetProcessDefaultCpuSets, GetProcessInformation(ProcessPowerThrottling / ProcessMemoryPriority), GetSystemCpuSetInformation(hGame), GetProcessTimes/QueryProcessCycleTime, and a wait for process exit.

TIER 2 – a separate short-lived handle with PROCESS_SET_LIMITED_INFORMATION|PROCESS_QUERY_LIMITED_INFORMATION: SetProcessDefaultCpuSets on the game.
- Make it a sweep dimension {unset (default), P-only {0-3}, all}. Never make P-only the default: Decision D says to let critical threads float across 3-4 cores, and an engine with 8+ workers would oversubscribe 4 cores.
- Verify by reading back with GetProcessDefaultCpuSets.
- On ERROR_ACCESS_DENIED make exactly one attempt, log it, and never retry or escalate.

TIER 3 – PROCESS_SET_INFORMATION. Expect anti-cheat drivers to strip it; use it on the stand-in and non-anti-cheat titles only:
- SetPriorityClass, capped at ABOVE_NORMAL_PRIORITY_CLASS. HIGH only as an explicit sweep value; REALTIME never.
- Pin HighQoS and honor timer resolution with SetProcessInformation(ProcessPowerThrottling, ControlMask=EXECUTION_SPEED|IGNORE_TIMER_RESOLUTION, StateMask=0). This matters because the harness's own window changes focus, which drops the game to Medium or Low QoS. The harness should also keep the game in focus and run on AC power, where the user-presence QoS drop does not apply.
- D3DKMTSetProcessSchedulingPriorityClass is experimental and for the stand-in only, gated on a measured benefit, because its access-right and privilege requirements are undocumented.

NEVER do any of the following:
- request PROCESS_VM_READ, PROCESS_VM_WRITE, PROCESS_VM_OPERATION, PROCESS_CREATE_THREAD, PROCESS_DUP_HANDLE or PROCESS_SUSPEND_RESUME, or enable SeDebugPrivilege, against the game;
- open per-thread handles to game threads (SetThreadSelectedCpuSets / SetThreadInformation);
- inject code, proxy DLLs or attach a debugger;
- use job objects or hard affinity on protected titles;
- use IFEO PerfOptions;
- write registry keys that are not documented.

LAUNCH STRATEGY:
(1) In-tree D3D12 stand-in, the Track B3 renderer:
- CreateProcessW with CREATE_SUSPENDED|EXTENDED_STARTUPINFO_PRESENT and PROC_THREAD_ATTRIBUTE_JOB_LIST. The job sets only JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, for clean teardown, with no affinity or priority limits.
- Apply CPU sets, priority and QoS on the creation handle, then ResumeThread.
- Immediately DuplicateHandle down to QUERY_LIMITED|SYNCHRONIZE and close the PROCESS_ALL_ACCESS handles.
- Also give the stand-in CLI flags (--cpu-sets, --qos, --priority) so it applies the same policy to itself through vi::runtime thread_policy. Differential-test the external path against the self-applied path; this validates vi_procctl before any commercial title.
(2) Anti-cheat titles (GTA V Enhanced with BattlEye, later GTA VI):
- Launch through the platform: ShellExecute the store URI, or let the user press Play. Rockstar forbids shortcut, .bat or command-line launches for GTA Online, and EAC requires its bootstrapper to be the game's parent.
- Detect the game process by image name with a Microsoft-Windows-Kernel-Process ETW real-time session (same Performance Log Users right as PresentMon), falling back to Toolhelp32 polling every 100-250 ms.
- Then apply Tier 1 and Tier 2, and attempt Tier 3 with graceful denial. Do not use CREATE_SUSPENDED: vi_tune is not the parent, and holding a full-access creation handle while the anti-cheat initializes is the pattern EAC documents as leading to hang and termination.
- Test GTA V in Story Mode with BattlEye still enabled before any online session, because BattlEye's FAQ says programs lead to kicks, not bans.
(3) Job-object hard affinity and launcher-affinity inheritance stay documented as rejected alternatives. Hard affinity overrides Thread Director and CPU sets, games cannot change it, the priority limit needs SeIncreaseBasePriorityPrivilege, and membership propagates down the anti-cheat bootstrapper chain.

Every sweep run records:
- the requested and the achieved knob state, including Win32 error codes;
- the effective power mode, the AC or battery state, and the Game Mode allocation flags;
- which process was in focus.
This lets the optimizer score only knob states that were really applied (1% and 0.1% lows and p99 from PresentMon).

**Risks.**

- It is untested whether BattlEye (GTA V) or a future GTA VI anti-cheat strips PROCESS_SET_LIMITED_INFORMATION in practice; Microsoft's documentation only says the callback list does not include it. If they do strip it, Tier 2 fails on protected titles and only Tier 0 (background shaping and power mode) remains.
- Even a handle to a protected game with limited rights can be observed: EAC lists open handles (third-party survey) and BattlEye reports processes holding handles. Keep handles short-lived and minimal, never hold one during anti-cheat startup, and accept that kicks can happen while no ban has been documented.
- Forcing the game onto P-cores only (logical 0-3) can hurt engines with 8 or more worker threads. Restricting to LP-E cores hurts badly, because LP-E has no L3. It must stay a measured sweep dimension, never a default.
- Game Mode core reservation, a CPU set allocated exclusively to the game, can make the game's own CPU-set requests ignored or conflict with them. Always log the Allocated and AllocatedToTargetProcess flags so results are interpretable.
- PowerSetUserConfiguredACPowerMode changes a system-wide user setting. If vi_tune crashes it must be restored from the persisted journal. Lenovo Vantage or Intel DTT may override it or map firmware modes differently; this is not verified.
- HIGH priority on the game can starve input, audio and DWM threads, and REALTIME is worse; both are documented by Microsoft. Background EcoQoS or BELOW_NORMAL priority on the store launcher or the anti-cheat service could break online play, hence the explicit exclusion list.
- Process-start detection through ETW needs Performance Log Users membership, which Microsoft warns exposes sensitive trace data. The Toolhelp polling fallback can miss the first 100-250 ms of the game's thread creation; process-default CPU sets should still apply to threads created before that, but this is not verified.
- D3DKMT GPU priority is an undocumented-privilege thunk meant for driver stacks. Under HAGS it may destabilize the Arc driver; keep it off for commercial titles.
- Writing a game's settings file between sweep runs, for example GTA V's settings.xml, may or may not fall under anti-cheat or integrity checks; this is not verified. Write only the documented user-settings file, never files in the game folder.
- GTA VI on PC is unreleased and its anti-cheat vendor and policies are unknown; every claim about it is unverified.

**Open questions.**

- Does BattlEye on GTA V Enhanced (Story Mode with BattlEye enabled) allow OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|PROCESS_SET_LIMITED_INFORMATION), and does SetProcessDefaultCpuSets then read back via GetProcessDefaultCpuSets? Same question for PROCESS_SET_INFORMATION and SetPriorityClass.
- Are process-default CPU sets inherited by child processes? Microsoft does not document it either way. Test with the stand-in spawning a child.
- Does SetProcessDefaultCpuSets retarget threads that are already running, or only new ones? The CPU Sets overview implies all threads without a thread-selected set. Verify with ETW CSwitch placement.
- Does PowerSetUserConfiguredACPowerMode need elevation on this Insider 26340 build, and does Lenovo Vantage or Intel Dynamic Tuning override the effective mode on the Yoga Slim 7i?
- What access right and privilege does D3DKMTSetProcessSchedulingPriorityClass need on a foreign process, and does it have any measurable effect with HAGS on Arc 140V driver 32.0.101.8860?
- On this 4P+4LP-E machine, does Game Mode actually reserve CPU sets for a foreground D3D12 game (AllocatedToTargetProcess), and which ones?
- Which process names make up the GTA V Enhanced and Rockstar Games Launcher chain? These are needed for the watcher's target name and the exclusion list, and are not verified here.
- Should the owner add their account to Performance Log Users (ETW capture without admin), or should vi_tune run elevated for sweeps only?

_29 sourced findings in the JSON._

## GTA V PC (Enhanced 2025 + Legacy) as the vi_tune rehearsal target: settings files, command-line/benchmark, anti-cheat, specs/Arc iGPU, DX12/RT/upscalers, GTA VI PC status, and a generic game-adapter design

**Recommendation.** Build the game adapter as data plus a small amount of code in the planned Track A component (src/tune, VI_BUILD_TUNE, library vi_tune). Each game is a JSON manifest, config/games/<id>.json, read through a single C++ interface. GTA VI should then need only a new manifest, not new code.

1) Manifest: config/games/gtav_enhanced.json and gtav_legacy.json.
- Identity: id, edition, d3d_api (12 or 11), stores {steam_appid 3240220 or 271590, rgl, epic}.
- Install discovery rules.
- process_match: an exe-name candidate list (GTA5_Enhanced.exe is UNVERIFIED) plus a fallback that picks the first process under the install dir to show PresentMon swap-chain presents.
- settings_files:
  - The primary file has format "xml_value_attr" and path template {KNOWNFOLDER:Documents}\Rockstar Games\GTAV Enhanced\settings.xml. Resolve it with SHGetKnownFolderPath(FOLDERID_Documents), verified in winsdk um/KnownFolders.h:87 and ShlObj_core.h:1046, so OneDrive redirection works. For Legacy, probe both 'GTAV' and 'GTA V'.
  - Companions are backup-only binaries: Profiles\*\pc_settings.bin and cfg.dat, per Rockstar Error Code 17.
- knobs: logical name to {xpath, encoding, allowed values, provenance}. Seed it only with ResScalingType {off:0, ssaa:1, fsr1:2, fsr3:3, dlss:4}, AAType and SamplingMode, all with provenance "pcgamingwiki-unverified". Mark every other knob unknown until learned.
- launch_modes:
  - story_no_ac: steam://run/3240220//-nobattleye/, or the RGL 'disable BattlEye' toggle.
  - online: platform launch, blank args, no process handles.
- benchmark: {kind: cli | menu_only | none, args [-benchmark, -benchmarkFrameTimes, -benchmarkIterations N, -benchmarkPass N], results_glob: {Documents}\Rockstar Games\<folder>\Benchmarks\*.txt}. Legacy is cli. Enhanced is menu_only (CLI UNVERIFIED) and may be none on iGPU.
- anti_cheat {vendor: BattlEye, kernel: true, forbidden_in_game_dir: [d3d9.dll, dxgi.dll, dsound.dll]}.

2) Interface:
```
class GameAdapter {
  probe() -> InstallInfo;                          // install, edition, exe file version, settings path, AC state
  read_settings() -> SettingsSnapshot;             // raw bytes + SHA-256 + parsed map
  plan(SettingsDelta) -> expected<WritePlan, Err>; // rejects unknown knobs and out-of-range values
  apply(const WritePlan&);
  restore(JournalId);
  launch(LaunchMode) -> RunHandle;                 // URI/launcher only; never CreateProcess on a protected exe
  start_benchmark(RunHandle) -> BenchMode;         // cli | operator_prompt | fixed_window
  collect(RunHandle) -> RunArtifacts;              // newest results file after run start + vi_capture CSV + vi_telemetry
  shutdown(RunHandle);
};
```
- apply() runs only when no target process is alive, because the game rewrites settings on exit. It writes the file atomically (temp file, then ReplaceFileW, verified in winbase.h:6315), journals the original first, and re-reads the result to confirm.
- If start_benchmark() finds no CLI benchmark, it falls back to a fixed-duration capture window: vi_capture --process_name/--timed, with warm-up discarded. A human starts the menu benchmark, or a deterministic idle scene runs.
- Scores always come from external PresentMon data: avg, 1% low, 0.1% low, p99 of MsBetweenPresents and MsBetweenDisplayChange. The game's own Benchmarks\*.txt is kept only as secondary evidence.

3) Schema learning mode ('vi_tune learn <game>'): snapshot all settings files, ask the owner to change one in-game option, then diff. The result is a proposed knob entry with provenance 'observed-on-this-machine'. This is how the resolution, VSync (Off/On/Half), Frame Limit, RT and upscaler element names get confirmed for GTA V. The same mode serves GTA VI the day an official PC build ships.

4) Run policy for GTA V:
- Run sweeps only in story_no_ac (Rockstar's official BattlEye-off path).
- Never run sweeps in Online.
- Leave launch args blank whenever BattlEye is on.
- Treat the GTA V Legacy CLI benchmark (D3D11, -benchmark -benchmarkFrameTimes) as the first fully automated end-to-end rehearsal of the pipeline.
- Use Enhanced (D3D12, FSR1/FSR3/SSAA scaling, no XeSS) as the realistic rehearsal, at 1920x1200 with VSync Half (a 30 fps lock on 60 Hz) and with VSync Off plus Frame Limit for headroom runs.
- Exclude Post FX Very High/Ultra unless the owner updates to driver 32.0.101.8974 or later.

**Risks.**

- The built-in benchmark may not be offered on the Arc 140V iGPU: PC Gamer saw it refused on an iGPU (ROG Ally X). The adapter needs a fixed-window PresentMon capture fallback, which is less repeatable than a canned run.
- Whether GTA V Enhanced honours -benchmark/-benchmarkFrameTimes is UNVERIFIED. Rockstar's CLI list does not separate editions and still lists DX10/11 flags; Corsair describes only menu access in Story Mode.
- The 258V/Arc 140V is below Rockstar's listed GPU tier. Integrated graphics 'may be incompatible' and Rockstar added 'under minimum specs' error messaging (TU 1.70, 2025-03-13), so the game might refuse settings or warn. The 128 MiB DXGI dedicated memory may trigger 'suggested limits' (detection method UNVERIFIED).
- There is no XeSS, so the Arc XMX upscaling path is unused. Only FSR1, FSR3/3.1 and SSAA scaling are available on Arc. Whether FSR frame generation works on Arc 140V in this title is UNVERIFIED.
- Settings are spread across settings.xml and the binary pc_settings.bin and cfg.dat. Writing only settings.xml may be overridden, and the game rewrites settings on exit, so writes must happen while the game is not running and be verified on relaunch.
- Enhanced settings.xml element names come from PCGamingWiki only (community). Rockstar documents no schema, and a title update can change element names or value encodings, so every knob needs re-verification after updates (key the manifest by exe file version).
- Path ambiguity: Rockstar writes 'GTAV' while PCGamingWiki Legacy writes 'GTA V'. Documents may be redirected to OneDrive.
- Anti-cheat: BattlEye is kernel-level and installed with the game, and Online requires blank launch arguments and a platform launch. Any process-handle tier of vi_procctl or settings sweep against Online risks kicks. No official statement covers PresentMon/ETW consumers.
- The installed driver 32.0.101.8860 predates the Intel fix (32.0.101.8974) for blurry items at Post FX Very High/Ultra in GTA V Enhanced on Core Ultra Series 2. Updating the driver is an owner decision (CLAUDE.md: never modify system installs).
- Entitlement needs internet ('periodic entitlement verification') and a Rockstar account, so unattended overnight sweeps can fail on sign-in or connectivity. -scofflineonly is documented, but its effect on Enhanced is UNVERIFIED.
- GTA VI PC does not officially exist. Any adapter field for it is a placeholder, and press rumours such as a Q1 2027 window must not drive design decisions.
- Rockstar's support site resets non-browser HTTP connections from this network (curl error 56). Automated doc re-verification must use a browser session.

**Open questions.**

- Does the owner have GTA V on PC, on which store (Steam 3240220/271590, Epic, RGL), and will they install both Enhanced and Legacy?
- On this Arc 140V, does Enhanced launch without an 'under minimum spec' block, and does the Story Mode Graphics menu offer the benchmark (Tab)?
- Does Enhanced accept -benchmark -benchmarkFrameTimes -benchmarkIterations via commandline.txt or Steam launch options, and with -nobattleye?
- Which of resolution, VSync (Off/On/Half), Frame Limit, ResScalingType, RT toggles and quality levels live in settings.xml and which in pc_settings.bin? Use the 'learn' diff mode once installed.
- What are the exact process names of the Enhanced game and the RGL/launcher chain? These are needed for vi_capture --process_name and the vi_procctl exclusion list.
- Will the owner update the Intel driver to 32.0.101.8974 or later before rehearsal, or should sweeps exclude Post FX Very High/Ultra?
- Does FSR 3 frame generation run on Arc 140V in Enhanced, and does it interact with VSync Half pacing on the 60 Hz panel?
- What is the exact Legacy Benchmarks\*.txt format with -benchmarkFrameTimes? It needs a real file to write and test the parser.

_28 sourced findings in the JSON._

## Track B2 RDNA2->DXIL toolchain inputs: AMD machine-readable ISA XML, isa_spec_manager, official LLVM 23.1.7 for gfx1030, HSA code-object ABI, and what Wave32 vs Xe2 SIMD16/32 means for translation

**Recommendation.** Recommended Track B2 pipeline, concretely:

0) Toolchain inputs, all project-local and verified.
- The official Windows LLVM binaries lack AMDGPU, so build LLVM 23.1.7 from the signed source tarball.
  - Add a source-tarball kind to config/deps.manifest.json and tools/fetch_deps.py: tarfile + lzma extraction, check the GitHub digest sha256:dad1251b…923c, GPG-verify the .sig against https://releases.llvm.org/release-keys.asc, and optionally run 'gh attestation verify --bundle'.
  - Add tools/llvm_amdgpu/build.py, run through tools/devenv.py: cmake -G Ninja -S llvm -DCMAKE_BUILD_TYPE=Release -DLLVM_TARGETS_TO_BUILD="AMDGPU;X86" -DLLVM_ENABLE_PROJECTS="clang;lld" -DLLVM_ENABLE_ASSERTIONS=ON -DLLVM_PARALLEL_LINK_JOBS=2 -DLLVM_RUNTIME_TARGETS=amdgcn-amd-amdhsa-llvm -DRUNTIMES_amdgcn-amd-amdhsa-llvm_LLVM_ENABLE_RUNTIMES=libclc.
  - Build only clang, lld, llvm-objdump, llvm-readobj, llvm-mc and libclc, and install into git-ignored third_party/llvm_amdgpu.
  - Fallback if the runtimes/libclc build fails on Windows: skip libclc and use -nogpulib.
- Fetch AMD_GPU_MR_ISA_XML_2026_08_06.zip (2,294,639 B) through a new gpuopen kind. Pin a trust-on-first-use sha256 in config/deps.lock.json, since AMD publishes no hash. Read the license inside before using it, and correct KNOWLEDGE_INDEX.md:112 accordingly.

1) Corpus.
- Write in-tree OpenCL C kernels under tests/gpu_corpus/kernels/*.cl: integer ALU, float ALU, LDS/barrier, atomics, divergent control flow, readlane/ballot via builtins.
- tools/gpu_corpus/build_corpus.py compiles them:
  - clang -x cl -cl-std=CL2.0 --target=amdgcn-amd-amdhsa-llvm (libclc path) or --target=amdgcn-amd-amdhsa -nogpulib (with a vi_amdgcn.h shim built on __builtin_amdgcn_workitem_id_x/workgroup_id_x/s_barrier)
  - -mcpu=gfx1030 -mcode-object-version=5 (pin it: the real default is 6), -mno-wavefrontsize64 (wave32 corpus first; wave64 variants later), -O3, --save-temps=obj
  - output: k.hsaco (ET_DYN via ld.lld)
- It also emits llvm-objdump -d --mcpu=gfx1030 text, llvm-readobj --notes metadata and a sha256 manifest.

2) Decoder: write our own, generated from the XML. Keep isa_spec_manager only as a test oracle.
- tools/gen_rdna2_tables.py (python -I, xml.etree, reject DOCTYPE/entities) emits src/gpu_xlat/generated/rdna2_isa_tables.inc containing:
  - encodings: identifier mask/values, Order, bitfields
  - instructions: (encoding, opcode) → name, operand fields/types/sizes/in-out flags, functional group
  - operand-type predefined values: inline constants, special registers
- src/gpu_xlat/rdna2_decoder.cpp returns numeric operands (reg class/index/count, inline constant, literal), instruction size and PC. IsaDecoder can't serve this role: it returns operands only as strings, has no size/PC fields, parses XML at runtime with tinyxml2 8.0.0, is C++17-only and rejects a whole stream on one bad dword.
- After audit_repo.py promote, build isa_spec_manager's isa_decoder as a test-only static library in a vi_add_test target with its own /W3 flags. Cross-check three ways over the corpus: own decoder, IsaDecoder::DecodeInstructionStream, and llvm-objdump text.

3) Loader.
- src/gpu_xlat/amdgpu_code_object.cpp reads EM_AMDGPU (224) ELF64: .text, '<k>.kd' in .rodata (parse the 64-byte KD: entry offset, RSRC1/2/3, enable_sgpr bits, WAVE32 bit, FLOAT_DENORM_MODE_32) and NT_AMDGPU_METADATA via a minimal MessagePack reader.

4) IR.
- CFG from scalar branches; s_setpc/s_swappc are rejected at first.
- Small typed SSA IR (register → SSA by Braun-style rewrite) with an explicit per-instruction EXEC predicate and a uniform/divergent lattice.
- Hand-written semantics per opcode from docs/vendor/amd_rdna2_isa.pdf plus the ACO README-ISA errata, because the XML has no semantics.
- Later passes: exec-mask idiom structurization (s_and_saveexec … s_or exec into if/else), readlane/ballot simplification, DCE. Use shadPS4's passes only as a read-only design reference.

5) HLSL emitter (src/gpu_xlat/hlsl_emitter.cpp).
- Shader shape: one cs entry with [numthreads(round_up(wg,32),1,1)] and [WaveSize(32)] (SM 6.6), so one guest wave32 is one host wave.
- Values: SGPR/SCC/VCC/EXEC/M0 as wave-uniform locals; VGPRs as individual uint locals, never dynamically indexed arrays.
- Control flow: wave-uniform 'uint pc; while(true) switch(WaveReadLaneFirst(pc))' block dispatcher, with VALU writes predicated on (exec >> WaveGetLaneIndex()) & 1.
- Wave identity: derive guest lane/wave IDs from WaveGetLaneIndex() plus GetGroupWaveIndex() (SM 6.10, if the driver supports it) or a groupshared atomic, not SV_GroupIndex.
- Cross-lane ops: ballot → WaveActiveBallot().x; readlane/DPP/swizzle → WaveReadLaneAt/QuadReadAcross*.
- Memory: LDS → groupshared, with [GroupSharedLimit] when the measured D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS allows more than 32 KB; global/flat 64-bit addresses → root RWByteAddressBuffer arena offset (va - base); kernarg → ByteAddressBuffer containing explicit plus COV5 hidden args.
- Compile with in-tree DXC 1.10.2611.19 through the existing src/gpu/shaders path: -T cs_6_6 (cs_6_10 when the SM 6.10 features are present) -HV 2021 -O3 -denorm ftz|preserve (taken from the KD) -Qembed_debug.

6) Dispatch harness (src/gpu_xlat/dispatch.cpp on vi_gpu).
- GPU-upload heap for kernarg and inputs, default heap for the arena, READBACK heap for results (no CPU reads of write-combined memory, because CacheCoherentUMA=FALSE).
- Optional trace UAV recording per-wave PC and register dumps.

7) Differential testing under tests/unit/gpu_xlat, via vi_add_test, correctness only:
- (a) A CPU RDNA2 wave32 interpreter (src/gpu_xlat/rdna2_interp.cpp, running the same IR/decoded instructions on the job system) against a C++ reference compiled from the same .cl source through a shim header.
- (b) GPU-translated output against the interpreter: bit-exact for integers, a per-op ULP budget for floats and transcendentals.
- (c) Decoder against llvm-objdump and IsaDecoder.

8) Measurements via hw_probe, before any decision depends on them: WaveLaneCountMin/Max, WaveSize(32) PSO acceptance, the VARIABLE_GROUPSHARED limit, Int64ShaderOps, SM 6.10 GetGroupWaveIndex support, and spill/occupancy behaviour of high-VGPR translated kernels. Defer wave64, which needs splitting into two host waves with LDS exchange, until the wave32 path is green.

Wire it all as a new VI_BUILD_GPU_XLAT CMake switch.

**Risks.**

- The official Windows LLVM 23.1.7 binaries contain no AMDGPU target, so a multi-hour local source build of clang+lld is needed. The build time on the 258V is not measured, and a Windows host build of libclc for amdgcn-amd-amdhsa-llvm is unverified.
- No published hash exists for the GPUOpen XML zip, so pinning is trust-on-first-use only. Its license is not stated on AMD's page, and MIT is asserted only by third parties until the zip's LICENSE is read.
- The clang default code object version (6) disagrees with AMDGPUUsage.rst (V5). Unpinned builds can silently change ELF e_flags and hidden-kernarg layout.
- Without ROCm device libs or libclc, OpenCL library calls (get_global_id, math) fail at ld.lld --no-undefined. The corpus must use the libclc path or __builtin_amdgcn_* shims, which skews the corpus away from 'typical' AMD-compiled code.
- Forcing [WaveSize(32)] on Xe2 may raise register pressure. About 64 live 32-bit values per lane fit in 128-GRF mode, against 256 VGPRs on RDNA2, so spills or PSO failures are possible. WaveLaneCountMin/Max (16-32) is not backed by a measured profile file in config/.
- EXEC-predicated, PC-dispatcher emulation is semantically safe but slow, and it relies on host-wave convergence that HLSL does not formally guarantee. Uniformity hints (WaveReadLaneFirst) and later structurization are needed.
- D3D does not guarantee a mapping from SV_GroupIndex to waves (hlsl-specs 0048). Guest code that assumes tid/32 = wave id needs virtualized work-item IDs. GetGroupWaveIndex needs SM 6.10 driver support, which is unmeasured on driver 32.0.101.8860.
- RDNA2 LDS up to 64 KB exceeds the default 32 KB groupshared limit unless the Intel driver reports a larger variable-groupshared limit.
- The FP semantics differ. Denorm modes come from the KD RSRC1, v_rcp/v_exp/v_log approximations differ from DXIL intrinsics, and DX10 clamp and IEEE mode bits apply. Differential tests need per-op ULP budgets, and exact equality only for integer code.
- isa_spec_manager bundles tinyxml2 8.0.0, which is within CVE-2024-50614/50615. Its Windows script only supports VS 2015-2022, and MSVC 14.51 /W4 /permissive- buildability is unverified because quarantine code may not be built. Keep it test-only, after audit and promote.
- Wave64 guest code (from -mwavefrontsize64, or console graphics shaders) cannot map 1:1 onto Xe2 (maximum 32 lanes). Cross-half lane ops need groupshared exchange plus barriers and are deferred.
- There is a policy conflict over GPL reuse. CLAUDE.md says no GPL code may be copied into the tree, while SCOPE_AND_LEGAL's 2026-12-09 revision allows private reuse. Treat shadPS4 as read-only until CLAUDE.md is reconciled.

**Open questions.**

- Does the RDNA2 XML in AMD_GPU_MR_ISA_XML_2026_08_06.zip use schema v1.0.0 or v1.1.0? Do its Description strings contain parseable pseudocode such as 'D.u = S0.u + S1.u' that could partly auto-generate semantics? This needs a verified download.
- Is WSL2 available on this machine? It would make the official Linux LLVM-23.1.7-Linux-X64 release (likely AMDGPU-enabled) a quicker alternative to a source build, though it is not Windows-native.
- What do the Arc 140V driver and Agility 1.621 actually report for WaveLaneCountMin/Max, MaxGroupSharedMemoryPerGroupCS, and SM 6.10 (GetGroupWaveIndex, GroupSharedLimit)? config/hardware_profile.json is missing and needs regenerating with hw_probe.
- Does clang 23 OpenCL on gfx1030 enable the private segment buffer or dispatch ptr user SGPRs by default for simple kernels? This decides whether the kernarg ptr is s[0:1] and needs one real compile to confirm.
- Does DXC/DXIL accept WaveReadLaneAt with a non-uniform lane index, which ds_bpermute_b32 needs, or does it require a groupshared fallback?
- Should CLAUDE.md's 'no GPL code copied' rule be updated to match SCOPE_AND_LEGAL's 2026-12-09 revision before shadPS4 IR passes are used beyond reading?

_34 sourced findings in the JSON._

## Architecture digest of the GPL/LGPL console HLE and translation projects on disk (KytyPS5, AnyPS5, shadPS4, SharpEmu, Prosperity, WinDurango, XValkyrie, Cxbx-Reloaded-legacy), with lessons for Track B1 (ISA bridge) and B2 (RDNA2 to DXIL shader translator)

**Recommendation.** B1 (ISA bridge, src/recompiler + src/runtime):
(1) Extend compat classify() in src/recompiler/compat.cpp.
- Add SemanticHazard "vendor-approx-reciprocal" for RCPPS, RCPSS, RSQRTPS and RSQRTSS and their VEX forms, as Strategy::TrampolinePatch with a policy enum {ieee_exact, amd_table}. Default to ieee_exact, because we have no AMD hardware to generate tables.
- Mark MONITORX as InlineRewrite to NOP3, MWAITX to PAUSE, and CLZERO as TrampolinePatch to 8×MOVNTI.
- Add a "guest-TLS segment access" hazard for fs:/gs: memory operands, and "guest syscall" (SYSCALL and INT 0x80) as HleDispatch.
(2) Add src/recompiler/patcher.{h,cpp} (vi_recomp) that executes a PatchPlan:
- Take function starts from PE .pdata RUNTIME_FUNCTION entries, or ELF .eh_frame_hdr.
- Reuse the existing cfg.cpp jump-table recovery to build a per-function branch-target set.
- Collect forward or backward RelocationSpans of at least 5 bytes that never contain a branch target.
- Re-encode moved instructions with ZydisEncoderDecodedInstructionToEncoderRequest plus ZydisEncoderEncodeInstructionAbsolute (third_party/zydis/include/Zydis/Encoder.h:449/429) into a vi::runtime::CodeCave from allocate_code_cave(), reserved directly after the image in the same GuestAddressSpace placeholder (KytyPS5/shadPS4 use 8 MiB).
- Write jmp rel32 plus NOP fill, and fall back to the existing sse4a_veh #UD path only where no span fits.
- Emit a JSON patch report with found/relocated/trapped/refused counts per class (KytyPS5 GuestInstructionPatchResult style).
(3) Loader integration:
- Map at the preferred base through GuestAddressSpace placeholders and MapViewOfFile3.
- Register .pdata with RtlAddGrowableFunctionTable (winnt.h:23867).
- Give static TLS a TEB.TlsSlots slot (offset 0x1480, derived from winternl.h); for MSVC-built PE guests, set _tls_index the way XValkyrie's static_tls does.
- Use a single import resolver: HLE registry, then allow-listed host export, then a generated fail-loud stub carrying (dll, symbol).
- For ELF/SysV inputs, generate Win64-to-SysV thunks with the Zydis encoder into exec_buffer, and refuse VEH traps while a red zone is live.
(4) Tests, through vi_add_test:
- For every rewrite class, a byte-blob differential test like KytyPS5's tests/macosSse4aTests.cpp: run the original semantics through our sse4a.h reference emulator and compare against the trampoline output.
- Cover the edge cases: EXTRQ/INSERTQ length 0/64, index 64 and above, and register versus immediate forms.
- Assert that RFLAGS, MXCSR and the upper YMM halves are preserved.

B2 (RDNA2 to DXIL), as a new component src/shader_xlate built with -DVI_BUILD_SHADER_XLATE=ON:
- Decoder generated from AMD's machine-readable RDNA2 ISA XML (GPUOpen isa_spec_manager is already in quarantine; follow AnyPS5's rdna2/gfx1013 form inventories).
- CFG and structurizer, then an SSA IR with explicit SCC/VCC/EXEC/M0 get/set pseudo-ops (shadPS4 opcodes.inc / KytyPS5 ValueOpcodes.inc design).
- Passes: SsaRewrite, ConstProp, ReadLaneElim, ResourceTracking/SrtWalker, Wave64Lowering chosen from the measured WaveLaneCountMin/Max (run hw_probe first; src/gpu/caps.cpp:441), and DCE.
- An HLSL emitter (ARCHITECTURE Decision B), compiled with the pinned DXC and validated.
- No single-lane wave approximations.
Tests:
- (a) Per-instruction D3D12 compute execution tests on the Arc 140V, mirroring shadPS4 tests/gcn.
- (b) Expected values from a C++ CPU wave interpreter of our IR (SharpEmu Gen5WaveInterpreter pattern) cross-checked against an LLVM-assembled gfx1030 corpus.
- (c) A per-instruction translation-audit report (Prosperity gcn_audit).
- (d) Device float probes for denormals and f16 NaNs before enabling native fast paths (AnyPS5).

Process: read these GPL sources for design only, re-implement in our own code, and record provenance in docs/KNOWLEDGE_INDEX.md. CLAUDE.md and ARCHITECTURE.md Decision H still forbid copying GPL code into the tree, so resolve that conflict with SCOPE_AND_LEGAL's revision before copying anything.

**Risks.**

- Policy conflict: CLAUDE.md ('no GPL/unlicensed code copied into this tree') and docs/ARCHITECTURE.md Decision H ('GPL code is never copied') contradict docs/SCOPE_AND_LEGAL.md's 2026-12-09 revision, which allows GPL reuse. Copying any code before reconciling them breaks the checked-in constitution. Also, AnyPS5 (GPL-2.0-only) and XValkyrie (GPL-3.0) are license-incompatible with each other if the result is ever distributed.
- WinDurango requires copying console DLLs out of a title's EmbeddedXvd (xg_x.dll, AcpHal.dll, ...). Its D3D11.X layouts (d3d11_x.g.h, keyed by XDK ABI versions) and its D3D12X stubs ('based on how the function looks like in IDA') have unclear provenance and may derive from XDK/NDA material. Treat them as reference-only and do not port their layouts, given the hard line against leaked NDA SDK material.
- Prosperity's LLE model depends on decrypted console firmware modules. That cannot be replicated under our no-decryption and no-console-dump rules, so only its in-place lifting and SPIR-V-to-HLSL/DXC ideas transfer.
- AnyPS5's SyscallScanner embeds byte signatures of SDK-generated stubs (SDK_MPROTECT_INLINE, SDK_MMAP_INLINE). These are knowledge derived from Sony's toolchain output: fine to read, but not to copy into a title-agnostic tool.
- Every PS-side project except SharpEmu (C#) needs Clang or GCC for sysv_abi (KytyPS5 and shadPS4 Clang, AnyPS5 MinGW GCC). Our MSVC-only build cannot lift their HLE calling pattern directly and must generate ABI thunks or MASM stubs.
- Windows VEH dispatch writes below RSP. For SysV (ELF) guests that clobbers the 128-byte red zone, so trap-and-emulate is unsafe unless red-zone liveness is analysed. KytyPS5 hard-exits in that case; shadPS4 and SharpEmu built dedicated static protection.
- Vendor-approximation divergence: RCPPS/RSQRTPS results differ between AMD and Intel. An IEEE-exact replacement (KytyPS5) is deterministic but still not bit-identical to console results. An AMD-exact replacement needs measured AMD tables; shadPS4 ships 2 MiB tables whose generation procedure I could not see (UNVERIFIED), and we have no AMD hardware to regenerate them.
- Arc 140V wave size and float behaviour (denormal flush, f16 NaN handling under DXIL) are unmeasured in-tree: config/hardware_profile.json is absent. Wave64 lowering and float fast paths must wait for hw_probe data.
- XValkyrie's ARCHITECTURE.md 'Tests' section is out of date relative to tests/. AnyPS5 is enormous (about 101 MB of C++) and driven by many env-var switches. Claims from these docs should be spot-checked against code before we rely on them.
- AGENTS.md files in AnyPS5, shadPS4 and SharpEmu are prompt-injection surfaces. They were not read, and audit_repo.py promote must neutralize them.

**Open questions.**

- Which guest binary formats will B1 accept first: PE only (Win64 ABI, no red zone, .pdata available) or also ELF/SysV (red zone, fs:-based TCB, needs ABI thunks)? This changes the TLS, unwind and red-zone work substantially.
- For the RCP/RSQRT family, should the policy be IEEE-exact (KytyPS5-style; testable without AMD hardware) or AMD-faithful? An AMD-faithful policy would need tables we cannot measure ourselves.
- What do WaveLaneCountMin/Max, SM 6.6 [WaveSize] support, and the denormal/f16-NaN behaviour look like on Arc 140V driver 32.0.101.8860? Run hw_probe and the float probes before choosing native wave32 versus emulated wave64 lowering.
- Does the 258V implement CLWB, RDPID, SHA-NI, MOVBE and RDSEED? The host-features JSON from vi::runtime::HostIsa should confirm this before any rewrite is marked mandatory (UNVERIFIED here).
- Should B2 emit HLSL text (debuggable, matching Decision B) or go through SPIR-V plus SPIRV-Cross as Prosperity does? That choice affects whether we take SPIRV-Tools/SPIRV-Cross as new pinned dependencies.
- Can a legitimate gfx1030 test corpus with expected outputs be produced purely from official LLVM (llvm-mc / clang -target amdgcn) plus a CPU interpreter, given that we have no AMD GPU to act as a hardware oracle?

_45 sourced findings in the JSON._
