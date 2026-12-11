# KNOWLEDGE INDEX — where to look for what

Generated 2026-12-09 from `docs/research/2026-12-09_reference_audit.json` (repo audits, discovery, fact-checks), `config/deps.lock.json` and `third_party/`. Licenses matter: **read** GPL/unlicensed code for architecture only; never copy it in.

## 1. Pinned SDKs on disk (official, hash-verified — `config/deps.lock.json`)

| Artifact | Version | Path | Verification | Used for |
|---|---|---|---|---|
| Microsoft.Direct3D.D3D12 | 1.621.0 | `third_party/agility_sdk` | nuget catalog packageHash; Defender clean=True | D3D12 Agility SDK runtime (D3D12Core.dll) + headers |
| Microsoft.Direct3D.DXC | 1.10.2611.19 | `third_party/dxc` | nuget catalog packageHash; Defender clean=True | DirectX Shader Compiler (HLSL->DXIL, SM 6.x) for offline shader/PSO pipeline |
| Microsoft.Direct3D.DirectStorage | 1.4.0 | `third_party/directstorage` | nuget catalog packageHash; Defender clean=True | DirectStorage runtime + GPU decompression |
| Microsoft.Windows.SDK.CPP | 10.0.28000.3231 | `third_party/winsdk` | nuget catalog packageHash; Defender clean=True | Windows SDK headers + build tools (rc/mt) without an admin install |
| Microsoft.Windows.SDK.CPP.x64 | 10.0.28000.3231 | `third_party/winsdk_x64` | nuget catalog packageHash; Defender clean=True | Windows SDK x64 import libs (kernel32, d3d12, dxgi, ...) |
| WinPixEventRuntime | 1.0.240308001 | `third_party/pix` | nuget catalog packageHash; Defender clean=True | PIX markers for GPU/CPU capture |
| https://github.com/zyantific/zydis.git | v4.1.1 | `third_party/zydis` | git a2278f1d254e; Defender clean=True | x86-64 decoder/encoder (MIT) for guest code analysis + patching |
| intel/xess@v3.0.2 | v3.0.2 | `third_party/xess` | github release asset digest; Defender clean=True | Intel XeSS SR / FG / XeLL SDK (Intel-signed redistributables) |

## 2. Reference source clones (shallow; `third_party/_quarantine/` until promoted by `security/audit_repo.py`)

| Clone | Use it for |
|---|---|
| `Cxbx-Reloaded__XbSymbolDatabase` | signature-based library-function identification in stripped x86 console binaries |
| `GPUOpen-LibrariesAndSDKs__D3D12MemoryAllocator` | D3D12 allocation strategies, GPU upload heap usage, defragmentation |
| `GPUOpen-Tools__isa_spec_manager` | AMD machine-readable ISA XML decoder API (RDNA2 decoder generation) |
| `GameTechDev__PresentMon` | frame-time/latency capture + PSO-compile ETW metrics (measurement tool source) |
| `N64Recomp__N64Recomp` | static-recomp pipeline structure (function discovery, symbol/config files, generated-code/runtime split) |
| `hedge-dev__XenonRecomp` | PPC→C++ recompiler used by UnleashedRecomp: jump tables, mid-asm hooks, per-title config model |
| `hedge-dev__XenosRecomp` | offline console-shader → HLSL translation template (container parsing, ALU mapping) |
| `intelxed__xed` | Intel reference x86 encoder/decoder with ISA-set/CPUID tagging (cross-check compat scanner) |
| `lifting-bits__remill` | precise x86-64 instruction semantics → LLVM IR (reference for lifter semantics) |
| `microsoft__D3D12TranslationLayer` | Microsoft's mapping-layer patterns: residency, deferred destruction, state tracking, batching |
| `microsoft__Detours` | PE function interception/trampolines (patching reference) |
| `microsoft__DirectStorage` | DirectStorage samples: GPU decompression, GDeflate/Zstd, BulkLoad |
| `microsoft__DirectX-Headers` | D3D12 headers + d3dx12 helpers (cross-check against Agility SDK headers) |
| `microsoft__DirectX-Specs` | normative D3D12 specs: Work Graphs, Enhanced Barriers, GPU Upload Heaps, Shader Cache, SM features |
| `microsoft__hlsl-specs` | HLSL proposals incl. 0035 LinAlg Matrix (SM 6.10) |
| `sawickiap__D3d12info` | exhaustive D3D12 caps dumping reference (cross-check hw_probe caps) |

## 3. Vendor documents (`docs/vendor/`, git-ignored; manifest + hashes in `docs/vendor/README.md`)

- `amd_rdna2_isa.pdf` — RDNA2 shader ISA (authoritative semantics + encodings)
- `intel_xe2_lunarlake_gpu_techtour.pdf` — Xe2-LPG / Arc 140V architecture
- `intel_lunarlake_arch_techtour.pdf` — Lunar Lake SoC, caches, memory-side cache
- `intel_lunarlake_power_threaddirector_techtour.pdf` — power management + Thread Director on Lunar Lake

## 4. Audited repositories (GitHub API metadata audit, nothing executed)

| Repo | Verdict | Stars | License | Reason / use |
|---|---|---|---|---|
| [N64Recomp/N64Recomp](https://github.com/N64Recomp/N64Recomp) | **TRUSTED_REFERENCE** | 8474 | MIT | Well-known, established static-recompilation project. MIT license, multi-contributor history, real source tree. No malicious indicators. The only binary is one  |
| [sp00nznet/ps3recomp](https://github.com/sp00nznet/ps3recomp) | **USABLE_WITH_AUDIT** | 771 | MIT | Real source with an active multi-contributor history from an owner account dating to 2013. No AV-disable or download-bait content, and the scripts are readable. |
| [Sahilg93/arm64-recompiler](https://github.com/Sahilg93/arm64-recompiler) | **REJECT_NONEXISTENT** | - |  | HTTP 404 and absent from the owner's public repo list. No canonical successor identified. An ARM64-target recompiler is also irrelevant for an x86-64 guest on a |
| [lifting-bits/remill](https://github.com/lifting-bits/remill) | **TRUSTED_REFERENCE** | 1948 | Apache-2.0 | Established Trail of Bits project with Apache-2.0 license, long history, and active multi-author commits. No malicious indicators. |
| [lifting-bits/mcsema](https://github.com/lifting-bits/mcsema) | **TRUSTED_REFERENCE** | 2793 | AGPL-3.0 | Legitimate Trail of Bits project with trusted provenance. Archived and superseded by remill/anvill, so useful as a historical design reference only. |
| [revng/revng](https://github.com/revng/revng) | **TRUSTED_REFERENCE** | 1818 | GPL-2.0 | Established company-backed project, active commits (2026-12-03), source only, no release binaries. |
| [GaloisInc/reopt](https://github.com/GaloisInc/reopt) | **TRUSTED_REFERENCE** | 344 | BSD-3-Clause | Reputable research organization (Galois, account from 2012), BSD-3-Clause, real source. Low activity but no malicious indicators. |
| [capstone-engine/capstone](https://github.com/capstone-engine/capstone) | **TRUSTED_REFERENCE** | 9249 | null (API returned n | De facto standard disassembler with long history, large contributor base, and active maintenance. No malicious indicators. |
| [zyantific/zydis](https://github.com/zyantific/zydis) | **TRUSTED_REFERENCE** | 4445 | MIT | Widely used, MIT, active maintenance, no binaries beyond source amalgamations. KytyPS5 also pulls zydis as a dependency. |
| [JonathanSalwan/Triton](https://github.com/JonathanSalwan/Triton) | **TRUSTED_REFERENCE** | 4391 | Apache-2.0 | Long-established, well-known RE tool from a reputable author, Apache-2.0, active. No malicious indicators. |
| [aengelke/rellume](https://github.com/aengelke/rellume) | **TRUSTED_REFERENCE** | 525 | LGPL-2.1 | Small but legitimate academic project from an established author, source only, no binaries, recently maintained. |
| [avast/retdec](https://github.com/avast/retdec) | **TRUSTED_REFERENCE** | 8677 | MIT | Corporate-owned (Avast), MIT, well known. No malicious indicators. Usefulness is limited by low maintenance. |
| [gmh5225/awesome-llvm-security](https://github.com/gmh5225/awesome-llvm-security) | **USABLE_WITH_AUDIT** | 899 | MIT | Harmless as a read-only link index, but never follow its 'replace username with gmh5225' advice. Always resolve each entry to the original upstream and audit th |
| [hedge-dev/XenonRecomp](https://github.com/hedge-dev/XenonRecomp) | **TRUSTED_REFERENCE** | 6797 | MIT | Well-known, MIT, source only, multi-contributor. No release binaries and no malicious indicators. |
| [shadps4-emu/shadPS4](https://github.com/shadps4-emu/shadPS4) | **TRUSTED_REFERENCE** | 34486 | GPL-2.0 | The leading open-source PS4 emulator, with a large contributor base, active development, and source-first workflow. No malicious indicators. |
| [red-prig/fpPS4](https://github.com/red-prig/fpPS4) | **TRUSTED_REFERENCE** | 2126 | LGPL-2.1 | Established, open-source PS4 compatibility layer from a long-standing author. Readable scripts, no malicious indicators. |
| [KytyPS5/KytyPS5](https://github.com/KytyPS5/KytyPS5) | **USABLE_WITH_AUDIT** | 13096 | GPL-2.0 | Substantial real source tree, CI-built releases by github-actions[bot], heavy multi-contributor history, a long-lived lead developer account, and a proper licen |
| [InoriRus/Kyty](https://github.com/InoriRus/Kyty) | **USABLE_WITH_AUDIT** | 3304 | MIT | Legitimate, well-known original project (MIT, established author), but it is dormant and its build depends on a committed opaque LFS executable. Read the source |
| [RPCS3/rpcs3](https://github.com/RPCS3/rpcs3) | **TRUSTED_REFERENCE** | 20595 | GPL-2.0 | Long-established flagship emulator, large contributor base, active (2026-12-07). No malicious indicators. |
| [xenia-canary/xenia-canary](https://github.com/xenia-canary/xenia-canary) | **TRUSTED_REFERENCE** | 2865 | NOASSERTION | Legitimate, long-running community fork of the official Xenia project, active, multi-contributor. Scripts are readable with no malicious indicators. |
| [boykopovar/AnyPS5](https://github.com/boykopovar/AnyPS5) | **USABLE_WITH_AUDIT** | 63834 | GPL-2.0 | This is a large source project, not a lure. It has about 115 MB of C++ source, real CI (26 workflow files), and every release is authored and uploaded by github |
| [heydemoura/PS5_Longshot](https://github.com/heydemoura/PS5_Longshot) | **REJECT_IRRELEVANT** | 287 | GPL-3.0 | The repo exists and the owner account is old (2013, Automattic employee per profile), so it is not an obvious malware lure. But its purpose is the reverse of th |
| [Snatukins/victory-render-lab](https://github.com/Snatukins/victory-render-lab) | **REJECT_SUSPICIOUS** | 8 | GPL-3.0 | Both upstreams it credits are blocked with HTTP 451 for DMCA: Marvisak/VIctory and TaynanGT/Vice-Tay (Take-Two notices of 2026-12-01). The notice against Marvis |
| [MRSEEO/VIctory-Intel-Arc](https://github.com/MRSEEO/VIctory-Intel-Arc) | **REJECT_SUSPICIOUS** | 75 | GPL-3.0 | It is built on three repositories that are now blocked with HTTP 451 under Take-Two DMCA notices of 2026-12-01 (Marvisak/VIctory, PastiiJay/klbf-lab, fxceless/v |
| [supernovae/intel-arc-inference-lab](https://github.com/supernovae/intel-arc-inference-lab) | **REJECT_IRRELEVANT** | 7 | MIT | The repo is legitimate: the owner is an established 2012 account (Byron Miller, Red Hat), the content is small Python/Zig, and there are no binaries. But it cov |
| [microsoft/GDK](https://github.com/microsoft/GDK) | **TRUSTED_REFERENCE** | 1781 | NOASSERTION (Microso | This is the authentic Microsoft org repo, actively maintained by Microsoft staff. The license is the catch. The EULA says anyone who 'obtains, downloads, access |
| [microsoft/Xbox-GDK-Samples](https://github.com/microsoft/Xbox-GDK-Samples) | **TRUSTED_REFERENCE** | 381 | MIT | Authentic Microsoft org repo under the MIT license, maintained by the ATG service account. No security concerns. Note that building the samples pulls in the GDK |
| [nullbrik/RageForge](https://github.com/nullbrik/RageForge) | **REJECT_NONEXISTENT** | - |  | The GitHub API returns 404 for nullbrik/RageForge with no rename redirect, and the owner's repo list has no such repo. This is likely an LLM hallucination. The  |
| [VIRUXE/rage-cli](https://github.com/VIRUXE/rage-cli) | **USABLE_WITH_AUDIT** | 40 | Unlicense | Established owner (2012 account, 86 repos), active pure-Rust source, permissive Unlicense, external PRs merged. The release binaries are hand-uploaded by the ow |
| [Kalmarv/rage-engine-formats](https://github.com/Kalmarv/rage-engine-formats) | **USABLE_WITH_AUDIT** | 1 | GPL-3.0 | Pure Rust source with no binaries, CI-driven releases, and an owner account from 2020 with 68 repos. It is very new and has almost no adoption (1 star), is main |
| [dexyfex/CodeWalker](https://github.com/dexyfex/CodeWalker) | **USABLE_WITH_AUDIT** | 795 | none (GitHub license | Authentic and well known, not malicious: the owner dates from 2017 and the project is widely used in GTA V modding. But it has no open-source license, so its co |
| [microsoft/DirectXShaderCompiler](https://github.com/microsoft/DirectXShaderCompiler) | **TRUSTED_REFERENCE** | 3717 | NOASSERTION (LLVM Re | Authentic Microsoft org repo, very active (pushed 2026-12-07), official signed releases, permissive NCSA license. |
| [microsoft/DirectX-Specs](https://github.com/microsoft/DirectX-Specs) | **TRUSTED_REFERENCE** | 864 | CC-BY-4.0 (docs) plu | Authentic Microsoft org repo with documentation only, an open license, and active updates. |
| [microsoft/DirectX-Headers](https://github.com/microsoft/DirectX-Headers) | **TRUSTED_REFERENCE** | 755 | MIT | Authentic Microsoft org repo, MIT, source only, actively maintained. |
| [microsoft/DirectX-Graphics-Samples](https://github.com/microsoft/DirectX-Graphics-Samples) | **TRUSTED_REFERENCE** | 6894 | MIT | Authentic Microsoft org repo, MIT, actively maintained. The release zips are official sample bundles. |
| [microsoft/DirectStorage](https://github.com/microsoft/DirectStorage) | **TRUSTED_REFERENCE** | 930 | MIT | Authentic Microsoft org repo, MIT, active, source and samples only. |
| [intel/xess](https://github.com/intel/xess) | **TRUSTED_REFERENCE** | 1034 | NOASSERTION (Intel S | Authentic Intel org repo with official releases. The binaries are expected for a closed, binary-only SDK. Verify the Authenticode signatures on the DLLs before  |
| [GPUOpen-Tools/radeon_gpu_analyzer](https://github.com/GPUOpen-Tools/radeon_gpu_analyzer) | **TRUSTED_REFERENCE** | 485 | MIT (tree also conta | Authentic AMD GPUOpen org repo with official installers. The installers/zips are expected first-party binaries. |
| [GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator](https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator) | **TRUSTED_REFERENCE** | 1067 | MIT | Authentic AMD GPUOpen org repo, MIT, actively maintained by AMD engineers. The single sample exe in bin/ is first-party; do not run it, just build from source. |
| [HansKristian-Work/vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) | **TRUSTED_REFERENCE** | 3090 | LGPL-2.1 | An authentic, widely used project from a well-known maintainer account (2016, 1232 followers), with active development and an LGPL-2.1 license. |

## 5. Discovered references (URL-only unless cloned above)


### a-ps5-hle-status

- [SharpEmu (PS5 emulator, C#)](https://github.com/sharpemu/sharpemu) — *established-oss*, GPL-2.0-or-later. A second from-scratch PS5 HLE codebase next to KytyPS5. Useful as a reference for loader and HLE module structure and for its public per-title compatibility tracking.
- [Prosperity (formerly PS4Delta) PS4/PS5 LLE sandbox](https://github.com/Force67/prosperity) — *established-oss*, GPL-2.0. The closest public match to the native-execution model. CPU code runs directly on AMD64, the GPU is translated to SPIR-V, and games run with the user's own dumped system modules (LLE) instead of HLE reimplementations. A 

### a-xbox-hle

- [WinDurango (Xbox One ERA translation layer)](https://github.com/WinDurango/WinDurango) — *established-oss*, LGPL-3.0. The most established public precedent for running Xbox One (ERA) title binaries on Windows by reimplementing the console libraries instead of emulating hardware. A reference for the Xbox PE-import HLE path.
- [XValkyrie (Xbox One + Series X|S translation layer and shader translator)](https://github.com/sammwyy/xvalkyrie) — *community-unverified*, GPL-3.0. Same architecture this project needs for Xbox: map the title EXE into a process, run its code natively, and reimplement imports such as d3d12_xs.dll, xgameruntime.dll and kernelx.dll on host D3D. It also translates Serie
- [xboxoneresearch community wiki](https://github.com/xboxoneresearch/wiki) — *community-unverified*, license n/a. Community documentation on the Xbox One/Series system OS, partitions and dev-mode environment. Background for Xbox OS/HLE behaviour. Use only as hints and verify everything.

### b-amd-gpu

- [AMD GPUOpen RDNA Performance Guide](https://gpuopen.com/learn/rdna-performance-guide/) — *official-vendor*, license n/a. Explains the wave32/wave64, LDS, export and memory behaviour that console shaders were tuned for. Helps predict which translated patterns will perform badly on Xe2.

### b-amd-isa

- [AMD RDNA 2 Instruction Set Architecture Reference Guide (PDF)](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf) — *official-vendor*, license n/a. The authoritative semantics and microcode encodings (chapters 12 and 13) for every RDNA2 SALU/VALU/SMEM/VMEM/DS/export instruction, including ray-tracing BVH and DOT ops. This is the base specification for an RDNA2-to-DX
- [AMD Machine-Readable GPU ISA Specifications (XML, includes RDNA2)](https://gpuopen.com/machine-readable-isa/) — *official-vendor*, MIT (**verified first-hand 2026-12-09**: every XML's `<Document>` carries `<License>MIT</License>`, `<Sensitivity>AMD Public Use.</Sensitivity>` and an AMD 2026 copyright; the zip `AMD_GPU_MR_ISA_XML_2026_08_06.zip` has no separate LICENSE file; TOFU-pinned in `config/deps.lock.json`, see `security/DEPENDENCY_AUDIT.md` §5.4). XML describing RDNA2 instructions, encodings, operands and descriptions (amdgpu_isa_rdna2.xml). Lets you generate a decoder and IR lifter for the shader recompiler instead of hand-typing tables. Fetch: `.venv/Scripts/python.exe -I tools/fetch_deps.py --only gpuopen` → `third_party/amd_isa_xml/`.
- [GPUOpen-Tools/isa_spec_manager (IsaDecoder API)](https://github.com/GPUOpen-Tools/isa_spec_manager) — *official-vendor*, MIT. AMD's C++ API for parsing the machine-readable ISA XML and decoding single instructions or whole shaders. A drop-in front end for an offline RDNA2 shader disassembler and lifter.
- [ACO README-ISA.md (unofficial GCN/RDNA ISA errata)](https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/amd/compiler/README-ISA.md) — *established-oss*, MIT. Lists places where AMD's ISA PDFs are wrong and hardware hazards (for example v_sad_u32, and s_bfe_* writing SCC). Essential so the recompiler reproduces actual RDNA2 behaviour, not the documented behaviour.
- [LLVM AMDGPU Backend User Guide (AMDGPUUsage)](https://llvm.org/docs/AMDGPUUsage.html) — *established-oss*, Apache-2.0 WITH LLVM-exception. Processor table for gfx1030-1036 (RDNA2), code-object, ELF note and kernel-descriptor formats, register-initialisation ABI and memory model. Needed to interpret shader-binary metadata and to cross-check ISA behaviour aga

### b-amd-pm4

- [Linux amdgpu nvd.h (GFX10 PM4 packet definitions)](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/amd/amdgpu/nvd.h) — *established-oss*, MIT (amdgpu headers). AMD-authored PACKET3 opcode and field definitions for Navi/GFX10, which covers RDNA2. Use it to decode PM4 type-3 packets such as SET_SH_REG, SET_CONTEXT_REG, DRAW_INDEX_*, DISPATCH_*, RELEASE_MEM and ACQUIRE_MEM.
- [ROCm/hrx-system PM4 reference docs](https://github.com/ROCm/hrx-system/tree/main/docs/reference/amd/gpu/pm4) — *official-vendor*, Apache-2.0. Unusually detailed prose documentation of PM4 semantics: packet framing, WAIT_REG_MEM, RELEASE_MEM/EOP, ACQUIRE_MEM cache ops, COPY_DATA/WRITE_DATA, indirect buffers and execute-indirect, cross-referenced to PAL, Mesa an
- [UMR - AMD GPU Userspace Register Debugger (PM4/IB decoder)](https://gitlab.freedesktop.org/tomstdenis/umr) — *established-oss*, MIT. AMD-originated tool whose library decodes rings and indirect buffers into PM4 packets, with pointers to IBs and shaders. A reference implementation for a PM4 stream parser and register-name decoding.

### b-amd-pm4-shader

- [Mesa src/amd (RADV, ACO, sid.h, ac_pm4, registers/gfx103.json)](https://gitlab.freedesktop.org/mesa/mesa/-/tree/main/src/amd) — *established-oss*, MIT. The best open reference for how RDNA2 (GFX10.3) PM4 streams are built and what the registers mean: sid.h packet opcodes, ac_pm4, ac_debug IB parsing, and the JSON register database gfx103.json. ACO is a production RDNA2 

### c-intel-cpu-scheduling

- [Intel 'Optimizing Threading for Gaming Performance'](https://www.intel.com/content/www/us/en/developer/articles/technical/optimizing-threading-for-gaming-performance.html) — *official-vendor*, license n/a. Intel's game-specific hybrid-CPU guidance: separate SIMD-heavy threads, raise priority for critical-path threads, and use EcoQoS or soft affinity for background threads. Relevant to mapping the console's 7-8 guest worker
- [Intel 'Optimizing Software for x86 Hybrid Architecture' (doc 348851)](https://cdrdv2-public.intel.com/818776/348851-optimizing-x86-hybrid-cpus.pdf) — *official-vendor*, license n/a. Thread Director, EcoQoS and HighQoS semantics, Windows PPM SchedulingPolicy and power-throttling API behaviour on hybrid parts. Use it for a deterministic thread-placement policy on Lunar Lake.

### c-intel-gpu

- [intel/intel-graphics-compiler (IGC)](https://github.com/intel/intel-graphics-compiler) — *official-vendor*, MIT (with third-party notices). Intel's production shader compiler (the DXIL/SPIR-V to Xe2 path). Use it to understand SIMD16/SIMD32 selection, register pressure (128 vs 256 GRF) and the patterns that compile poorly from translated RDNA2 shaders.
- [Intel oneAPI GPU Optimization Guide (2025.2) - Xe GPU Architecture](https://www.intel.com/content/www/us/en/docs/oneapi/optimization-guide-gpu/2025-2/intel-xe-gpu-architecture.html) — *official-vendor*, license n/a. The only official Intel optimisation guide with an Xe2-LPG (Lunar Lake) column. It gives 8 Xe-cores and 64 vector engines, SIMD16/32 only (no SIMD8), a 512-bit GRF, 128 KB SLM per Xe-core, 8 MB L3, and large-GRF mode hal
- [Intel Arc A-series Graphics Gaming API Developer and Optimization Guide](https://www.intel.com/content/www/us/en/developer/articles/guide/arc-a-series-gaming-api-developer-optimization.html) — *official-vendor*, license n/a. The newest official Intel D3D12 game-optimisation guide that I could find. It covers PSO creation threading, descriptor-heap changes, barriers and resource placement. It targets Xe-HPG (Alchemist), not Xe2, so treat its 
- [Xe2 and Lunar Lake GPU Deep Dive (Intel Tech Tour 2024 PDF)](https://cdrdv2-public.intel.com/824434/2024_Intel_Tech%20Tour%20TW_Xe2%20and%20Lunar%20Lakes%20GPU.pdf) — *official-vendor*, license n/a. Official Xe2-LPG facts for the Arc 140V: 8 Xe-cores, 8 RT units, 8 MB L2, native ExecuteIndirect, 3x vertex fetch and mesh shading, and a larger HiZ cache. Tells you which console-style GPU-driven rendering paths will be
- [Intel Graphics Open Source Programmer's Reference Manuals (latest: Alchemist)](https://www.intel.com/content/www/us/en/docs/graphics-for-linux/developer-reference/1-0/overview.html) — *official-vendor*, license n/a. Hardware PRMs (command streamer, EU ISA, memory). There is no Xe2 or Lunar Lake PRM: the newest is the 2023 Alchemist/Arctic Sound-M platform. For Xe2 specifics, fall back to IGC and the Mesa intel/compiler sources.
- [D3d12info (and D3d12infoDB) by Adam Sawicki](https://github.com/sawickiap/D3d12info) — *established-oss*, MIT. Dumps every D3D12 cap: Work Graphs tier, Enhanced Barriers, GPUUploadHeapSupported, SM level, wave sizes and DXR tier. Run it once on the Arc 140V to settle which D3D12 features the translation layer can rely on. The pub

### cpu-isa-diff

- [AMD64 Architecture Programmer's Manual Vol. 3 (24594 r3.37) and Vol. 4 (26568)](https://docs.amd.com/v/u/en-US/24594_3.37) — *official-vendor*, license n/a. The authoritative definitions of AMD-only instructions a Zen 2 binary can contain: SSE4a EXTRQ/INSERTQ/MOVNTSS/MOVNTSD (Vol. 4), CLZERO, RDPRU, MONITORX/MWAITX and AMD CPUID leaves. These are needed to write exact binary
- [AMD Software Optimization Guide for Family 17h Models 30h+ (Zen 2, pub. 56305)](https://www.amd.com/system/files/TechDocs/56305.zip) — *official-vendor*, license n/a. Zen 2 microarchitecture and instruction latency tables. Used to understand timing assumptions baked into console code, such as spin-wait and PAUSE behaviour and CCX cache topology, that differ on Lion Cove and Skymont.
- [Intel Software Development Emulator (SDE) 10.13.1](https://www.intel.com/content/www/us/en/download/684897/intel-software-development-emulator.html) — *official-vendor*, license n/a. Runs binaries under a custom CPUID (-cpuid_in) and emulated ISA, and can produce instruction-mix histograms. Use it to (1) find which non-Intel or unsupported opcodes a guest actually executes and (2) regression-test pat
- [Intel XED (X86 Encoder Decoder)](https://github.com/intelxed/xed) — *official-vendor*, Apache-2.0. Intel's reference x86 encoder and decoder with ISA-set and CPUID-feature tagging per instruction. It has an AMD datafiles directory, so a static scanner can tag every instruction in the guest .text by ISA extension and f
- [InstLatx64 CPUID dumps (Lunar Lake 00B06D1, Zen 2)](https://github.com/InstLatx64/InstLatx64) — *established-oss*, license n/a. Raw CPUID dumps for the exact host (GenuineIntel00B06D1_LunarLake_04_CPUID.txt) and for Zen 2 parts. Lets you build the guest-versus-host feature diff (SSE4a, CLZERO, RDPRU, MWAITX and others) and a CPUID-spoof table.
- [uops.info instruction latency and throughput tables](https://uops.info/table.html) — *established-oss*, license n/a. Measured per-instruction latency, throughput and port data for Zen 2 and for Arrow Lake-P/E (Lion Cove/Skymont-family cores). Lunar Lake itself is not listed. Use it to check whether replacement sequences for AMD-only op

### d-static-recomp-success

- [hedge-dev/UnleashedRecomp](https://github.com/hedge-dev/UnleashedRecomp) — *established-oss*, GPL-3.0. Best-known complete static-recomp port (Xbox 360 PPC). Why it worked: XenonRecomp codegen plus a per-game config, a hand-written renderer translation layer for D3D12 and Vulkan instead of GPU emulation, and all shaders c
- [hedge-dev/XenosRecomp (console shader binaries to HLSL to DXIL)](https://github.com/hedge-dev/XenosRecomp) — *established-oss*, MIT. A working template for offline console-GPU shader translation. It parses the shader container and reflection, maps ALU ops, emits HLSL with goto-free control flow (a while/switch on pc, flattened when simple), and compil
- [ReXGlue SDK (Xbox 360 recompilation runtime and toolkit)](https://github.com/rexglue/rexglue-sdk) — *established-oss*, license n/a. Turns the XenonRecomp approach into a reusable SDK and runtime (PPC to C++ ahead of time, kernel HLE derived from Xenia), with a CLI and API docs. A reference for packaging a generic per-title recompile, HLE runtime and 
- [MarathonRecomp (Sonic '06 via XenonRecomp)](https://github.com/sonicnext-dev/MarathonRecomp) — *established-oss*, GPL-3.0. A second independent success with the same toolchain. Shows which parts of the XenonRecomp and UnleashedRecomp stack generalise across titles and which need per-game work.

### d-x86-guest-precedent

- [Cxbx-Reloaded (original Xbox, x86 guest HLE precedent)](https://github.com/Cxbx-Reloaded/Cxbx-Reloaded-legacy) — *established-oss*, GPL-2.0. Long-running x86-on-x86 console HLE. It executes guest x86 code directly on Windows and replaces kernel and XDK library calls with host implementations. The closest historical analogue to running a Zen 2 console binary o
- [XbSymbolDatabase (signature-based SDK function identification)](https://github.com/Cxbx-Reloaded/XbSymbolDatabase) — *established-oss*, MIT. Technique reference for finding statically linked SDK and library functions in a stripped console binary by byte-pattern signatures, so they can be redirected to HLE. Needed wherever the guest links engine or SDK code st

### e-asset-streaming

- [DirectStorage 1.4 and Game Asset Conditioning Library 1.2 GA announcement](https://devblogs.microsoft.com/directx/directstorage-1-4-and-the-game-asset-conditioning-library-1-2-are-now-available/) — *official-vendor*, license n/a. Zstd (RFC 8878) and GDeflate are both GA, with GPU Zstd decompression via an open-source compute shader and CPU fallback. GACL shuffle and BLER apply to BC textures. Use it to design console-pack to DirectStorage repacki

### e-d3d12

- [DirectX Agility SDK downloads and 1.621 retail announcement (Shader Model 6.10 / LinAlg)](https://devblogs.microsoft.com/directx/agility-sdk-1-621-retail-and-shader-model-6-10/) — *official-vendor*, license n/a. Current retail D3D12 baseline (Agility 1.621, 2 Dec 2026). SM 6.10 LinAlg Matrix, DebugBreak, GetGroupWaveIndex, variable groupshared, UAV-of-depth and a device-default PSDB for Advanced Shader Delivery. The landing page
- [Shader Model 6.9 retail: DXR 1.2 SER and OMM (Agility 1.619)](https://devblogs.microsoft.com/directx/shader-model-6-9-retail-and-more/) — *official-vendor*, license n/a. Retail release notes for Shader Execution Reordering (HitObject), Opacity Micromaps, long vectors and Advanced Shader Delivery APIs. Background for mapping RDNA2 BVH-intersect shader code onto DXR 1.2.
- [DirectX-Specs: Work Graphs (page)](https://microsoft.github.io/DirectX-Specs/d3d/WorkGraphs.html) — *official-vendor*, CC-BY-4.0. Spec for GPU-driven work expansion, a possible target for console GPU-driven dispatch chains. Intel Xe2 driver support was unconfirmed as of late 2025 (a third-party survey listed only RDNA3+ and Ampere+), so check caps 
- [DirectX-Specs: Enhanced Barriers and GPU Upload Heaps (pages)](https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html) — *official-vendor*, CC-BY-4.0. Enhanced Barriers give the closest D3D12 analogue to the PM4 ACQUIRE_MEM/RELEASE_MEM cache and sync model. GPU Upload Heaps (D3D12GPUUploadHeaps.html) give CPU-writable VRAM, which on a UMA Lunar Lake approximates the co
- [HLSL spec proposal 0035: LinAlg Matrix (SM 6.10)](https://microsoft.github.io/hlsl-specs/proposals/0035-linalg-matrix) — *official-vendor*, MIT. Normative HLSL design for Thread, Wave and ThreadGroup matrix ops that replaced Cooperative Vectors (proposal 0029). Relevant if translated RDNA2 WMMA-style or packed-dot shader code should map to hardware matrix paths (

### e-win32-scheduling

- [Win32 Quality of Service (EcoQoS) and SetThreadInformation(ThreadPowerThrottling)](https://learn.microsoft.com/en-us/windows/win32/procthread/quality-of-service) — *official-vendor*, license n/a. Official QoS levels (High, Medium, Low, Utility, Eco) and the THREAD_POWER_THROTTLING_EXECUTION_SPEED ControlMask/StateMask pattern for steering guest threads toward P-cores or LP-E cores. Note that GetThreadInformation 
- [Win32 CPU Sets](https://learn.microsoft.com/en-us/windows/win32/procthread/cpu-sets) — *official-vendor*, license n/a. GetSystemCpuSetInformation (EfficiencyClass per core) and SetThreadSelectedCpuSets, the recommended soft-affinity mechanism for pinning frame-critical guest threads to the 4 Lion Cove cores.
- [Microsoft GDK: Game Performance in Hybrid CPU Environments](https://docs.xbox.com/build/gdk-and-engines/guides/hybrid-cpu-performance) — *official-vendor*, license n/a. Microsoft's 2026 guidance with sample code. Let critical threads float across 3-4 or more cores and restrict them to P-cores only when there are at least 3 P-cores. Spin briefly before WaitForSingleObject, use about 2%-o

### f-frame-pacing

- [Intel PresentMon (capture and analysis)](https://github.com/GameTechDev/PresentMon) — *official-vendor*, MIT. Frame-time and latency capture: CPU-start-based 2.x metrics, GPUBusy/GPUWait and display timings. v2.6.0 added D3D12 PSO-compilation metrics via ETW (count, duration, busy %), which suits measuring shader and PSO stutter
- [PIX on Windows (2612.02)](https://devblogs.microsoft.com/pix/pix-2612-02/) — *official-vendor*, license n/a. Official D3D12 GPU capture, timing and debug tool with day-one support for Agility 1.621. The main GPU profiler to use now that Intel GPA is end-of-life (2025.1 was the final release; downloads were to be withdrawn in 20
- [DXGI flip model, tearing/VRR and waitable swap chain docs](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/for-best-performance--use-dxgi-flip-model) — *official-vendor*, license n/a. Official present-path rules: FLIP_DISCARD, ALLOW_TEARING/VRR, and GetFrameLatencyWaitableObject (learn.microsoft.com/.../nf-dxgi1_3-idxgiswapchain2-getframelatencywaitableobject) for pacing a guest that expects console v

### f-pso-caching

- [DirectX-Specs: D3D12 Shader Cache APIs (D3DSCache for mapping layers) and Advanced Shader Delivery](https://microsoft.github.io/DirectX-Specs/d3d/ShaderCache.html) — *official-vendor*, CC-BY-4.0. Microsoft's API for persisting expensive translated shaders. It explicitly cites 'mapping layers built on top of D3D12' as the use case. Related specs: ShaderCacheRegistrationAPI.md (SODB/PSDB), DeviceDefaultPSDB.html an
- [Unreal Engine PSO Precaching and Bundled PSO Cache docs](https://dev.epicgames.com/documentation/unreal-engine/pso-precaching-for-unreal-engine) — *official-vendor*, license n/a. Production-proven strategy against PSO stutter: async precompile, a small bundled cache for global PSOs, and a loading screen gated on outstanding compiles. Many PS5 and Xbox titles are UE-based, so this also explains th

### f-translation-layer

- [microsoft/D3D12TranslationLayer](https://github.com/microsoft/D3D12TranslationLayer) — *official-vendor*, MIT. Microsoft's own library for mapping higher-level graphics work onto D3D12: residency, deferred destruction, batching, resource-state tracking and descriptor management. A proven skeleton for the console-GPU-to-D3D12 runt

### g-rage-formats

- [Sollumz (GTA V asset formats for Blender)](https://github.com/Sollumz/Sollumz) — *established-oss*, GPL-3.0. Open GPL implementation of GTA V resource formats (ydr, yft, ybn, ydd, ycd, ymap, ytyp, in XML/CodeWalker interchange). A readable, independently written format reference that complements CodeWalker.
- [gtamods wiki: RPF archive and GTA V file formats](https://gtamods.com/wiki/RPF_archive) — *community-unverified*, license n/a. Long-standing community wiki. It lists RPF version magics (RPF7 = GTA V, RPF8 = RDR2, RPF9 = GTA VI) and links GTA V resource pages. Note it has no structural detail for RPF7 or RPF8, so CodeWalker remains the practical 
- [citizenfx/fivem (rage-formats-x, vfs-impl-rage), owned by Take-Two](https://github.com/citizenfx/fivem) — *official-vendor*, Rockstar Games Creator Platform License (proprietary; some files LGPL). Rockstar-owned source with RAGE structure headers (pgBase, rmcDrawable, fragType, phBound, gtaDrawable) and an RPF VFS for GTA V (five) and RDR2 (rdr3). Clean-room caution: the licence restricts use and reading it may ta

### legal-risk

- [GitHub DMCA notices from Take-Two against VIctory/xcl (Dec 2026)](https://github.com/github/dmca/blob/master/2026/12/2026-12-01-take-two-6.md) — *official-vendor*, license n/a. Legal-risk signal for this project. On 2026-12-01 Take-Two had Marvisak/VIctory and its fork network of about 2.7k repos disabled. xcl-dev/xcl was blocked on 2026-12-03, and about 21 Take-Two notices were filed on Dec 1-

### loader-patching

- [LIEF (Library to Instrument Executable Formats)](https://github.com/lief-project/LIEF) — *established-oss*, Apache-2.0. One API to parse and modify both ELF (PS5-derived) and PE (Xbox) images: sections, relocations, imports and exports, and adding segments. Speeds up building the loader, relocator and patch-injection tooling.
- [Microsoft Detours](https://github.com/microsoft/Detours) — *official-vendor*, MIT. Microsoft's PE function-interception library. Use it to redirect guest imports and inlined thunks to HLE implementations and to insert trampolines when patching unsupported instructions in place.
- [DynamoRIO](https://github.com/DynamoRIO/dynamorio) — *established-oss*, license n/a. Runtime binary instrumentation on Windows x64. A fallback and discovery tool: trap and emulate AMD-only opcodes that static analysis missed (for example SSE4a in JIT or self-modifying code), and trace coverage to confirm
- [Ghidra](https://github.com/NationalSecurityAgency/ghidra) — *established-oss*, Apache-2.0. Scriptable static analysis (x86-64 and ELF/PE loaders, P-code IR) for finding function boundaries, jump tables and AMD-only instruction sites, and for scripting patch generation. A free alternative to the listed lifters.
- [Microsoft PE Format specification](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format) — *official-vendor*, license n/a. The authoritative PE/COFF layout: headers, sections, base relocations, import/export/TLS/exception (.pdata) directories. The .pdata unwind data gives reliable function boundaries for static analysis of Xbox title EXEs.

## 6. Verified facts (fact-check with sources — full text in the research JSON)

| Topic | Verdict | Corrected / confirmed value |
|---|---|---|
| 1. GTA VI release date | CONFIRMED | Released 19 November 2026 at midnight local time in all regions. It was delayed twice: from 2025 to 26 May 2026 (announced May 2025), then to 19 Nov 2026 (announced 6 Nov 2025). |
| 1. GTA VI platforms | CONFIRMED | PlayStation 5 (with PS5 Pro enhancements: PSSR and RT shadows) and Xbox Series X/S only. No PS4 or Switch 2 version. Rockstar says the target is 30 fps. |
| 1. GTA VI PC version | PARTIAL | As of 2026-12-09, Rockstar and Take-Two have made no formal PC announcement, date or specs. The closest thing is Take-Two's GitHub DMCA notice of 2026-12-01. It says leaked Xbox/PS5 builds (from about 20 Nov 2026) are being recomp |
| 2. Core Ultra 7 258V core configuration | CONFIRMED | 8 cores (4 P + 4 LP-E) and 8 threads. ARK lists Hyper-Threading: No. Tested on this machine (a 258V): CPUID leaf 0x1A gives LP0-3 = Core (0x40) and LP4-7 = Atom (0x20), and GetLogicalProcessorInformationEx reports the SMT flag as  |
| 2. Core Ultra 7 258V clocks | CONFIRMED | P-core max turbo 4.8 GHz, LP E-core max turbo 3.7 GHz, base clock 2.2 GHz for both P and LP-E cores. Integrated GPU max dynamic frequency 1.95 GHz. |
| 2. Core Ultra 7 258V power | CONFIRMED | Processor Base Power 17 W, Maximum Turbo Power 37 W, Minimum Assured Power 8 W. Some third-party sites list 30 W, which is wrong; ARK says 37 W. |
| 2. Lunar Lake cache sizes | CONFIRMED | 12 MB L3 ('Smart Cache') shared only by the 4 P-cores, plus 2.5 MB (2,560 KB) L2 per Lion Cove core. The 4 Skymont LP-E cores share a 4 MB L2, which is their last-level cache; they have no access to the L3. There is also an 8 MB m |
| 2. Lunar Lake ISA extensions | CONFIRMED | Supported: AVX2, FMA, AVX-VNNI, SHA (SHA-NI), plus AVX-IFMA, AVX-VNNI-INT8, AVX-VNNI-INT16, AVX-NE-CONVERT, CMPccXADD, SHA512, SM3, SM4, GFNI, VAES and VPCLMULQDQ. Not supported: AVX-512, AMX and AVX10. Evidence from this machine: |
| 2. Lunar Lake SSE4a (EXTRQ/INSERTQ) | CONFIRMED | Not supported. CPUID 0x80000001 ECX bit 6 (SSE4A) is 0 on this 258V. Running EXTRQ xmm0,8,0 (66 0F 78 C0 08 00) and INSERTQ xmm0,xmm1 (F2 0F 79 C1) each raised STATUS_ILLEGAL_INSTRUCTION 0xC000001D. SSE4a is AMD-only and has never |
| 3. Arc 140V configuration | CONFIRMED | 8 Xe2 cores with 64 vector engines (512-bit), 64 XMX engines (2048-bit, 8 per Xe-core), 8 ray tracing units, 8 samplers, 2 geometry pipelines, 4 pixel backends and 8 MB L2. That is 1024 FP32 lanes. TechPowerUp's '128 XMX/EUs' coun |
| 3. Arc 140V clock and throughput | CONFIRMED | 1.95 GHz on the 258V (2.05 GHz on the 288V). FP32 is about 3.99 TFLOPS, worked out as 1024 lanes x 2 FLOP x 1.95 GHz; Intel does not publish this on ARK, and TechPowerUp gives 3.994. INT8 XMX is 64 TOPS on the 258V per ARK ('GPU P |
| 3. Arc 140V DirectX 12 Ultimate / mesh / DXR | CONFIRMED | ARK lists DirectX 12.2. Queried on this 258V (Arc 140V, PCI ID 8086:64A0, driver 32.0.101.8860, OS D3D12 runtime 10.0.26100.10032): MaxSupportedFeatureLevel 12_2, RaytracingTier 1.1, MeshShaderTier 1, SamplerFeedbackTier 1.0, Wave |
| 3. Arc 140V highest Shader Model | PARTIAL | On this machine (driver 32.0.101.8860, June 2026, OS runtime), asking for SM 6.9 returns HighestShaderModel = 6.8; the OS runtime rejects a 6.10 request with E_INVALIDARG. Microsoft's SM 6.9 retail table (Agility 1.619) lists only |
| 3. Work Graphs on Intel | PARTIAL | On this Arc 140V with driver 32.0.101.8860, D3D12_FEATURE_D3D12_OPTIONS21 reports WorkGraphsTier = 10 (Tier 1.0) and ExecuteIndirectTier 1.0. I found no Microsoft or Intel support table or release note that documents Intel Work Gr |
| 4. PS5 GPU/memory | CONFIRMED | Sony's official figure is 'up to 2.23 GHz (10.3 TFLOPS)', with 16 GB GDDR6 on a 256-bit bus at 448 GB/s. 36 CUs x 64 x 2 x 2.23 GHz = 10.28 TF. The 36 CU count comes from Cerny's 'Road to PS5' talk, not Sony's spec table. |
| 4. PS5 CPU | CONFIRMED | AMD Ryzen Zen 2, 8 cores / 16 threads, variable frequency up to 3.5 GHz. |
| 4. Xbox Series X / S | CONFIRMED | Series X: 52 CUs @ 1.825 GHz = 12.15 TF (Microsoft says '12 TFLOPS'), with 16 GB GDDR6 on a 320-bit bus. Bandwidth is split: 10 GB at 560 GB/s and 6 GB at 336 GB/s. CPU is 8 cores at 3.8 GHz (3.6 GHz with SMT). Series S: 4 TFLOPS  |
| 4. Lunar Lake memory bandwidth | CONFIRMED | 8533 MT/s x 16 bytes = 136.5 GB/s peak theoretical. ARK lists LPDDR5X-8533 and 2 memory channels but gives no bandwidth number; the 136.5 GB/s figure is calculated. |
| 5. Agility SDK 1.621.0 | CONFIRMED | NuGet Microsoft.Direct3D.D3D12 1.621.0 was published 2026-12-01 (UTC); the blog announced it 2026-12-02. D3D12SDKVersion is 621, shipped with DXC 1.10.2611. Headline features: Shader Model 6.10 to retail (LinAlg Matrix, DebugBreak |
| 5. Shader Model 6.9 retail | CONFIRMED | Yes. SM 6.9 has been retail since Agility SDK 1.619.0 (NuGet 2026-02-24, blog 2026-02-26) with DXC v1.9.2602. It includes long vectors, 16-bit float specials, required 16/64-bit ops, and DXR 1.2 (OMM and SER). |
| 5. Shader Model 6.10 in DXC 1.10.2611.19 | CONFIRMED | Retail. GitHub release v1.10.2611 ('DX Compiler Release for November 2026', 2026-12-02, not a prerelease) 'adds production support for Shader Model 6.10'. NuGet Microsoft.Direct3D.DXC 1.10.2611.19 is a non-preview version. The SM  |
| 5. Cooperative vectors / LinAlg status and IHV support | PARTIAL | Cooperative Vectors never reached retail. It was a preview in SM 6.9 (Agility 1.717.0-preview, May 2025), was deprecated in the SM 6.9 retail release, and was 'fully removed' from DXC in 1.10.2605.2. LinAlg Matrix replaced it and  |
| 6. DirectStorage 1.4.0 release and features | CONFIRMED | Previews: 1.4.0-preview1 (2026-03-09, announced at GDC) and preview2 (2026-06-16). Final 1.4.0 was published on NuGet 2026-11-24 and announced on the DirectX blog 2026-12-01, together with GACL 1.2. Features: built-in CPU and GPU  |
| 6. DirectStorage Windows requirements | PARTIAL | The 1.4 materials don't restate OS requirements. Microsoft's standing DirectStorage requirements: Windows 10 version 1909 or later (same as the Agility SDK); Windows 11 adds the optimized storage stack and BypassIO (NVMe, stornvme |
| 7. Intel XeSS SDK 3.0.x | CONFIRMED | Versions: v3.0.0 (2026-03-09) added 3x/4x Multi-Frame Generation for Intel Arc GPUs; v3.0.1 (2026-04-17) and v3.0.2 (2026-07-24, XeLL 1.3.2.10) followed. Components: XeSS-SR, XeSS-FG (including MFG) and XeLL. API support: SR runs  |
| 8. PS5 emulation status (late 2026) | PARTIAL | shadPS4 is PS4-only (an 'Initial PS5 support' PR was closed 2 May 2026), and it is active with v0.21 out 30 Oct 2026. The original InoriRus/Kyty ('PS4 & PS5 emulator') has had no pushes since May 2024 and only ran homebrew and sim |
| 8. Xbox Series X|S emulation/decryption | PARTIAL | There is no public way to decrypt retail XVC/XVD packages. ScarlettX (a clean-room HLE layer) lists 'Encrypted retail XVC/XVD decryption' at 0% and tests only on an unencrypted commercial title. Other early projects work only with |
| 9. Lunar Lake UMA / CacheCoherentUMA | PARTIAL | The memory is shared (on-package LPDDR5X, with the 8 MB memory-side cache in front of it). Queried on this 258V (driver 32.0.101.8860): D3D12_FEATURE_DATA_ARCHITECTURE1 reports UMA = TRUE, CacheCoherentUMA = FALSE, IsolatedMMU = T |
| 9. GPU Upload Heaps on Lunar Lake | CONFIRMED | Yes. On this machine, D3D12_FEATURE_DATA_D3D12_OPTIONS16.GPUUploadHeapSupported = TRUE (and DynamicDepthBiasSupported = TRUE) with the OS runtime and driver 32.0.101.8860. GPU Upload Heaps have been retail since Agility SDK 1.613. |
| 10. SetThreadSelectedCpuSets | CONFIRMED | Sets the thread's selected CPU Sets, overriding the process default; passing NULL with count 0 clears it back to the process default. It needs THREAD_SET_LIMITED_INFORMATION access, cannot fail with valid parameters, and requires  |
| 10. EfficiencyClass semantics | CONFIRMED | Microsoft: 'CPU Sets with higher numerical values of this field have home processors that are faster but less power-efficient.' On this 258V, GetSystemCpuSetInformation and GetLogicalProcessorInformationEx both report EfficiencyCl |
| 10. ThreadPowerThrottling (EcoQoS) | CONFIRMED | Uses THREAD_POWER_THROTTLING_STATE (Version = THREAD_POWER_THROTTLING_CURRENT_VERSION). ControlMask = StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED gives EcoQoS (LowQoS before Windows 11). ControlMask = EXECUTION_SPEED with  |
| 10. Intel Thread Director interaction | CONFIRMED | Thread Director sends hardware classification and feedback hints to the OS, and Windows makes the final placement decision. Windows 11 extended the PowerThrottling API (EcoQoS) together with Intel. Thread Director hints apply amon |

### Sources behind the wave-3/4 fixes (2026-12-11; details in `docs/PHASE1_DESIGN.md`, wave-3/4 notes)

| Topic | Source | Used for |
|---|---|---|
| PresentData deferral | PresentMon v2.6.1 `PresentData/PresentMonTraceConsumer.cpp` (commit `95d0312a`): `UpdateReadyCount` :2536-2558, `DequeuePresentEvents` :3626-3640, `WaitingForFlipFrameType` :2218-2221 / :1417-1466, `WaitingForFrameId` :3565-3577 / :2357-2408, stale-deferral rule :2455-2467, `ProcessStop` :2861-2886, first-present discard :2180-2189 | end-of-trace release in `pm_session.cpp` |
| ETW session end | Microsoft Learn: `CloseTrace` (`ERROR_CTX_CLOSE_PENDING`: no new events after the call); `EVENT_TRACE_PROPERTIES.FlushTimer` (0 = 1 s flush for real-time sessions) | capture drain at stop |
| Last present displayed | Microsoft Learn: "DXGI flip model" (`GetLastPresentCount` = `DXGI_FRAME_STATISTICS.PresentCount`); `IDXGISwapChain::GetFrameStatistics` remarks (`DwmFlush` on hardware flip-queue systems); `DwmFlush` in the SDK's `um/dwmapi.h` | refrender teardown wait |
| XeLL | `xell_developer_guide_english.md` (Integration Checklist, Frame Limiter, Markers, Requirements); `xell.h`:88-91 (`minimumIntervalUs`), :214 (`m_sim_start_ts` in ns), :230-236 (`xellGetFramesReports` is "for debugging purpose") | frame cap through XeLL; report attribution |
| D3D barriers and memory model | microsoft/DirectX-Specs `d3d/WorkGraphs.md` (read-only quarantine copy, commit `67433135`): :4417 relaxed model, :4429-4431 group and device scopes only, :4433 `GROUP_SYNC` only in group-uniform flow control, :4499-4501 `AllMemoryBarrierWithGroupSync` definition; Microsoft Learn `AllMemoryBarrierWithGroupSync` remarks | `b2_backend` scheduler and LDS sync points |
| NaN bits | Microsoft Learn "Floating-point rules (Direct3D 11)" (NaN bit pattern unspecified); RDNA2 ISA guide (`docs/vendor/amd_rdna2_isa.pdf`) §3.5 p.15, §12.8, V_LOG_F32 p.140, V_SQRT_F16 p.146; IEEE 754-2008 §6.2.3 | B2 NaN rule |

## 7. Local searchable docs

`tools/ingest_ref_docs` indexes public doc trees (start with `third_party/_quarantine/microsoft__DirectX-Specs` and `microsoft__hlsl-specs`) into `ref_docs_local/index.sqlite`; query with `tools/ingest_ref_docs/query.py`.


## 8. Console HLE / translation references (GPL — read for ideas only, never copied)

Shallow clones in `third_party/_quarantine/`, audited (see `security/DEPENDENCY_AUDIT.md` §4).

| Clone | License | Use it for |
|---|---|---|
| `KytyPS5__KytyPS5` | GPL-2.0 | PS5 translation layer: ELF loading, libSce* HLE, Prospero GPU command processing, RDNA2 shader recompiler → SPIR-V |
| `boykopovar__AnyPS5` | GPL-2.0 | PS5 executable relinking to native + reimplemented PRX libraries; AGC → SPIR-V shader recompilation |
| `shadps4-emu__shadPS4` | GPL-2.0 | Mature PS4 HLE: loader, kernel/libs HLE, Liverpool (GCN) command processor, shader recompiler IR |
| `sharpemu__sharpemu` | GPL-2.0 | Second PS5 HLE codebase (C#): loader/HLE module structure, crash capture |
| `Force67__prosperity` | GPL-2.0 | Native-execution model (CPU code runs directly on AMD64), GPU → SPIR-V |
| `WinDurango__WinDurango` | (see repo) | Xbox One ERA titles on Windows by reimplementing console libraries (WinRT surface) |
| `sammwyy__xvalkyrie` | GPL-3.0 | Xbox One/Series translation-layer design (title EXE mapped into a process, imports reimplemented) |
| `Cxbx-Reloaded__Cxbx-Reloaded-legacy` | GPL-2.0 | Long-running x86-on-x86 console HLE precedent (direct execution + kernel/XDK replacement) |
