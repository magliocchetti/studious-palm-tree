# Knowledge index — sources and references

This is the list of sources behind studious-palm-tree. The project rule is that every hardware
number comes either from `config/hardware_profile.json` (measured on the target laptop) or from a
source cited here, and every API detail from a real header or a primary specification. For example,
the 17 W / 37 W power budget that the background shaper's design comment gives as its reason
(`src/procctl/include/vi/procctl/shaper.h`) comes from Intel ARK through §6.2 below.

Built on 2026-12-09 from the reference audit (`docs/research/2026-12-09_reference_audit.json`),
`config/deps.lock.json` and `third_party/`; updated on 2026-12-11 for the Phase 1 promotions and
sources. Values that change over time (GitHub stars, licences as reported by the GitHub API,
fact-check verdicts) are as of 2026-12-09 unless a line says otherwise. Licences matter: GPL and
unlicensed code is read for architecture ideas only and never copied (`docs/SCOPE_AND_LEGAL.md`).

## 1. Pinned SDKs and data on disk

Fetched by `tools/fetch_deps.py` from official channels and recorded in `config/deps.lock.json`; the
audit trail is `security/DEPENDENCY_AUDIT.md` §1 and §5.4. `third_party/` is git-ignored, so none of
this is committed.

| Artifact | Version | Path | Verification | Used for |
|---|---|---|---|---|
| Microsoft.Direct3D.D3D12 (Agility SDK) | 1.621.0 | `third_party/agility_sdk` | NuGet catalog hash; Authenticode 15/15 Microsoft; Defender clean | `D3D12Core.dll` loaded next to every D3D12 executable, and the D3D12 headers |
| Microsoft.Direct3D.DXC | 1.10.2611.19 | `third_party/dxc` | NuGet catalog hash; Authenticode 12/12 Microsoft; Defender clean | HLSL → DXIL at build time (`cmake/ViShaders.cmake`) and at run time for the B2 backend |
| Microsoft.Direct3D.DirectStorage | 1.4.0 | `third_party/directstorage` | NuGet catalog hash; Authenticode 6/6 Microsoft; Defender clean | DirectStorage runtime and GPU decompression (`src/gpu_ext` probe, refrender streamer) |
| Microsoft.Windows.SDK.CPP | 10.0.28000.3231 | `third_party/winsdk` | NuGet catalog hash; Authenticode 278/278 Microsoft; Defender clean | Windows SDK headers and build tools without an admin install |
| Microsoft.Windows.SDK.CPP.x64 | 10.0.28000.3231 | `third_party/winsdk_x64` | NuGet catalog hash; no PE files; Defender clean | Windows SDK x64 import libraries |
| WinPixEventRuntime | 1.0.240308001 | `third_party/pix` | NuGet catalog hash; Authenticode 4/4 Microsoft; Defender clean | PIX event markers: imported as `vi::pix` (`cmake/ViDeps.cmake`), but no target links it yet |
| Zydis (with the Zycore submodule) | v4.1.1, commit `a2278f1d254e` | `third_party/zydis` | git tag and commit recorded; Defender clean | x86-64 decoder and encoder (MIT) for the Track B1 patcher |
| Intel XeSS SDK | 3.0.2 (`XeSS_SDK_3.0.2.zip`) | `third_party/xess` | GitHub release asset sha256; 4 runtime DLLs signed by Intel, 5 unsigned sample executables never run; Defender clean | XeSS-SR, XeSS-FG and XeLL (probe and refrender features) |
| AMD machine-readable GPU ISA XML | `AMD_GPU_MR_ISA_XML_2026_08_06.zip` | `third_party/amd_isa_xml` | trust-on-first-use sha256 `82404f11…c082e2` (AMD publishes no hash; owner-approved exception, `security/DEPENDENCY_AUDIT.md` §5.4); no PE files; Defender clean | RDNA2 decoder tables (`tools/gen_rdna2_tables.py`) |

## 2. Reference source trees

Third-party source is cloned shallow into `third_party/_quarantine/`, audited with
`security/audit_repo.py` (results in `security/DEPENDENCY_AUDIT.md` §4) and promoted out of
quarantine only when it becomes a build input. Quarantined trees are read, never built or run.

### 2.1 Promoted (build or test inputs)

| Tree | Version | Licence | Promoted | Used for |
|---|---|---|---|---|
| `third_party/GameTechDev__PresentMon` | v2.6.1, commit `95d0312a` | MIT; `IntelPresentMon/ControlLib/igcl/igcl_api.h` is Intel-proprietary, read at build time and never committed | 2026-12-09 | `src/capture` compiles a hash-locked subset (`config/pm_subset.lock.json`); `src/refrender` emits PresentMon application markers through `Provider/`; `src/telemetry` uses the IGCL header |
| `third_party/GPUOpen-Tools__isa_spec_manager` | commit `72073654` | MIT (bundles tinyxml2 8.0.0, zlib licence) | 2026-12-10 | test-only oracle for the RDNA2 decoder (`tests/unit/gpu_xlat/isa_oracle`) |

### 2.2 Quarantined: permissive licences and documentation

| Clone | Licence (root file) | Use it for |
|---|---|---|
| `Cxbx-Reloaded__XbSymbolDatabase` | MIT | signature-based library-function identification in stripped x86 console binaries |
| `GPUOpen-LibrariesAndSDKs__D3D12MemoryAllocator` | MIT | D3D12 allocation strategies, GPU upload heap usage, defragmentation |
| `GameTechDev__PresentMon__dev-02aa0982` | MIT | the unreleased development tree whose line numbers the Phase 1 research cites (differences from v2.6.1: `security/DEPENDENCY_AUDIT.md` §5.2) |
| `N64Recomp__N64Recomp` | MIT | static-recompilation pipeline structure (function discovery, symbol and config files, generated-code/runtime split) |
| `hedge-dev__XenonRecomp` | MIT | PowerPC → C++ recompiler behind UnleashedRecomp: jump tables, mid-asm hooks, per-title configuration |
| `hedge-dev__XenosRecomp` | MIT | offline console-shader → HLSL translation (container parsing, ALU mapping) |
| `intelxed__xed` | Apache-2.0 | Intel's reference x86 encoder/decoder with ISA-set and CPUID tagging (cross-check for the compatibility scanner) |
| `lifting-bits__remill` | Apache-2.0 | precise x86-64 instruction semantics → LLVM IR (reference for lifter semantics) |
| `microsoft__D3D12TranslationLayer` | MIT | Microsoft's mapping-layer patterns: residency, deferred destruction, state tracking, batching |
| `microsoft__Detours` | MIT | PE function interception and trampolines (patching reference) |
| `microsoft__DirectStorage` | MIT | DirectStorage samples: GPU decompression, GDeflate/Zstd, BulkLoad |
| `microsoft__DirectX-Headers` | MIT | D3D12 headers and d3dx12 helpers (cross-check against the Agility SDK headers) |
| `microsoft__DirectX-Specs` | CC BY 4.0 (code samples: `LICENSE-CODE`) | normative D3D12 specifications: Work Graphs, Enhanced Barriers, GPU Upload Heaps, Shader Cache, shader model features |
| `microsoft__hlsl-specs` | MIT | HLSL proposals, including 0035 LinAlg Matrix, 0048 Group Wave Index and 0049 Variable Groupshared Memory (SM 6.10) |
| `sawickiap__D3d12info` | MIT | exhaustive list of D3D12 caps (cross-check for `src/gpu/caps.cpp`); the tree vendors binaries, so it is never run |

### 2.3 Quarantined: GPL and LGPL (read for ideas only, never copied)

| Clone | Licence (root file) | Use it for |
|---|---|---|
| `KytyPS5__KytyPS5` | GPL-2.0 | PS5 translation layer: ELF loading, libSce* HLE, GPU command processing, RDNA2 shader recompiler → SPIR-V |
| `boykopovar__AnyPS5` | GPL-2.0 | relinking PS5 executables to native code with reimplemented PRX libraries; shader recompilation → SPIR-V |
| `shadps4-emu__shadPS4` | GPL-2.0 | mature PS4 HLE: loader, kernel and library HLE, GCN command processor, shader recompiler IR |
| `sharpemu__sharpemu` | GPL-2.0 | a second PS5 HLE codebase (C#): loader and HLE module structure, crash capture |
| `Force67__prosperity` | GPL-2.0 | native-execution model (CPU code runs directly on AMD64), GPU → SPIR-V |
| `WinDurango__WinDurango` | LGPL-3.0 | running Xbox One (ERA) titles on Windows by reimplementing the console libraries (WinRT surface) |
| `sammwyy__xvalkyrie` | GPL-3.0 | Xbox One / Series translation-layer design (title EXE mapped into a process, imports reimplemented) |
| `Cxbx-Reloaded__Cxbx-Reloaded-legacy` | GPL-2.0 | long-running x86-on-x86 console HLE precedent (direct execution, kernel and XDK replacement) |

## 3. Vendor documents

PDFs in `docs/vendor/` are git-ignored; file names, SHA-256 hashes and official download URLs are in
`docs/vendor/README.md`.

- `amd_rdna2_isa.pdf` — RDNA2 shader ISA reference guide: authoritative semantics and encodings
  (cited by page in the B2 semantics table).
- `intel_xe2_lunarlake_gpu_techtour.pdf` — Xe2-LPG / Arc 140V architecture.
- `intel_lunarlake_arch_techtour.pdf` — Lunar Lake SoC, caches, memory-side cache.
- `intel_lunarlake_power_threaddirector_techtour.pdf` — Lunar Lake power management and Thread
  Director.
- Intel *Optimizing Software for x86 Hybrid Architecture* (document 348851) refuses scripted
  downloads; fetch it by hand from the URL in `docs/vendor/README.md`.

## 4. Audited repositories

Metadata audit through the GitHub API on 2026-12-09; nothing was cloned or executed for this audit.
`security/DEPENDENCY_AUDIT.md` §3 summarises the verdicts.

| Repository | Verdict | Stars | Licence | Reason |
|---|---|---|---|---|
| [N64Recomp/N64Recomp](https://github.com/N64Recomp/N64Recomp) | TRUSTED_REFERENCE | 8474 | MIT | Well-known, established static-recompilation project. MIT license, multi-contributor history, real source tree. No malicious indicators. The only binary is one optional mod-tool release asset. |
| [sp00nznet/ps3recomp](https://github.com/sp00nznet/ps3recomp) | USABLE_WITH_AUDIT | 771 | MIT | Real source with an active multi-contributor history (owner account from 2013), readable scripts, no AV-disable or download-bait content. Young, heavily AI-assisted and ships prebuilt archives: read the source only and audit before building. |
| [Sahilg93/arm64-recompiler](https://github.com/Sahilg93/arm64-recompiler) | REJECT_NONEXISTENT | - | - | HTTP 404 and absent from the owner's public repo list. No canonical successor identified. An ARM64-target recompiler is also irrelevant for an x86-64 guest on an x86-64 host. |
| [lifting-bits/remill](https://github.com/lifting-bits/remill) | TRUSTED_REFERENCE | 1948 | Apache-2.0 | Established Trail of Bits project with Apache-2.0 license, long history, and active multi-author commits. No malicious indicators. |
| [lifting-bits/mcsema](https://github.com/lifting-bits/mcsema) | TRUSTED_REFERENCE | 2793 | AGPL-3.0 | Legitimate Trail of Bits project with trusted provenance. Archived and superseded by remill/anvill, so useful as a historical design reference only. |
| [revng/revng](https://github.com/revng/revng) | TRUSTED_REFERENCE | 1818 | GPL-2.0 | Established company-backed project, active commits (2026-12-03), source only, no release binaries. |
| [GaloisInc/reopt](https://github.com/GaloisInc/reopt) | TRUSTED_REFERENCE | 344 | BSD-3-Clause | Reputable research organization (Galois, account from 2012), BSD-3-Clause, real source. Low activity but no malicious indicators. |
| [capstone-engine/capstone](https://github.com/capstone-engine/capstone) | TRUSTED_REFERENCE | 9249 | not reported by the API (a `LICENSES/` directory is in the tree) | De facto standard disassembler with long history, large contributor base, and active maintenance. No malicious indicators. |
| [zyantific/zydis](https://github.com/zyantific/zydis) | TRUSTED_REFERENCE | 4445 | MIT | Widely used, MIT, active maintenance, no binaries beyond source amalgamations. Pinned as a dependency here (§1). |
| [JonathanSalwan/Triton](https://github.com/JonathanSalwan/Triton) | TRUSTED_REFERENCE | 4391 | Apache-2.0 | Long-established, well-known RE tool from a reputable author, Apache-2.0, active. No malicious indicators. |
| [aengelke/rellume](https://github.com/aengelke/rellume) | TRUSTED_REFERENCE | 525 | LGPL-2.1 | Small but legitimate academic project from an established author, source only, no binaries, recently maintained. |
| [avast/retdec](https://github.com/avast/retdec) | TRUSTED_REFERENCE | 8677 | MIT | Corporate-owned (Avast), MIT, well known. No malicious indicators. Usefulness is limited by low maintenance. |
| [gmh5225/awesome-llvm-security](https://github.com/gmh5225/awesome-llvm-security) | USABLE_WITH_AUDIT | 899 | MIT | Harmless as a read-only link index, but never follow its 'replace username with gmh5225' advice. Always resolve each entry to the original upstream and audit that separately. |
| [hedge-dev/XenonRecomp](https://github.com/hedge-dev/XenonRecomp) | TRUSTED_REFERENCE | 6797 | MIT | Well-known, MIT, source only, multi-contributor. No release binaries and no malicious indicators. |
| [shadps4-emu/shadPS4](https://github.com/shadps4-emu/shadPS4) | TRUSTED_REFERENCE | 34486 | GPL-2.0 | The leading open-source PS4 emulator, with a large contributor base, active development, and source-first workflow. No malicious indicators. |
| [red-prig/fpPS4](https://github.com/red-prig/fpPS4) | TRUSTED_REFERENCE | 2126 | LGPL-2.1 | Established, open-source PS4 compatibility layer from a long-standing author. Readable scripts, no malicious indicators. |
| [KytyPS5/KytyPS5](https://github.com/KytyPS5/KytyPS5) | USABLE_WITH_AUDIT | 13096 | GPL-2.0 | Substantial real source tree, CI-built releases, heavy multi-contributor history and a proper licence; no AV-disable, admin or download-bait content. A very young organisation with unverified star counts and binary download paths (FFmpeg prebuilts, auto-updater): source only, after audit. |
| [InoriRus/Kyty](https://github.com/InoriRus/Kyty) | USABLE_WITH_AUDIT | 3304 | MIT | Legitimate, well-known original project (MIT, established author), but it is dormant and its build depends on a committed opaque LFS executable. Read the source only; do not run its build scripts or fetch LFS objects. |
| [RPCS3/rpcs3](https://github.com/RPCS3/rpcs3) | TRUSTED_REFERENCE | 20595 | GPL-2.0 | Long-established flagship emulator, large contributor base, active (2026-12-07). No malicious indicators. |
| [xenia-canary/xenia-canary](https://github.com/xenia-canary/xenia-canary) | TRUSTED_REFERENCE | 2865 | NOASSERTION | Legitimate, long-running community fork of the official Xenia project, active, multi-contributor. Scripts are readable with no malicious indicators. |
| [boykopovar/AnyPS5](https://github.com/boykopovar/AnyPS5) | USABLE_WITH_AUDIT | 63834 | GPL-2.0 | A large real source project (about 115 MB of C++, 26 CI workflows, releases built by github-actions[bot]), not a lure. It grew extremely fast, ships large prebuilt Windows binaries, is GPL-2.0-only and works on decrypted PS5 executables: documentation reference only, under clean-room discipline. |
| [heydemoura/PS5_Longshot](https://github.com/heydemoura/PS5_Longshot) | REJECT_IRRELEVANT | 287 | GPL-3.0 | Exists and the owner account dates from 2013, so not an obvious lure, but it works in the opposite direction (it builds a PS5 homebrew title and says 'No PC builds'). |
| [Snatukins/victory-render-lab](https://github.com/Snatukins/victory-render-lab) | REJECT_SUSPICIOUS | 8 | GPL-3.0 | Non-fork copy (so it escaped the network takedown) of code whose credited upstreams, Marvisak/VIctory and TaynanGT/Vice-Tay, are blocked with HTTP 451 under Take-Two DMCA notices of 2026-12-01; the VIctory notice names GTA VI and its console builds. Owner display name 'EAC Bypasser 123'. Provenance and legal taint disqualify it. |
| [MRSEEO/VIctory-Intel-Arc](https://github.com/MRSEEO/VIctory-Intel-Arc) | REJECT_SUSPICIOUS | 75 | GPL-3.0 | Built on three repositories blocked with HTTP 451 under Take-Two DMCA notices of 2026-12-01 (Marvisak/VIctory, PastiiJay/klbf-lab, fxceless/victory-fork); a non-fork copy with squashed history (3 commits, about 7.9 MB of Rust) whose content points to a single RAGE title. Provenance and legal taint disqualify it. |
| [supernovae/intel-arc-inference-lab](https://github.com/supernovae/intel-arc-inference-lab) | REJECT_IRRELEVANT | 7 | MIT | Legitimate (established account, small Python/Zig source, no binaries) but about LLM inference on Linux with discrete Arc Pro cards. |
| [microsoft/GDK](https://github.com/microsoft/GDK) | TRUSTED_REFERENCE | 1781 | Microsoft Game Development Kit License Agreement (2026-11-03) | Authentic Microsoft repository. Its EULA binds anyone who 'obtains, downloads, accesses, installs, uses, copies, modifies, or distributes the GDK' without a click-through, and Section 2.3 bans reverse engineering and any use 'not expressly licensed'. Referenced by URL only; Microsoft Learn is used instead. |
| [microsoft/Xbox-GDK-Samples](https://github.com/microsoft/Xbox-GDK-Samples) | TRUSTED_REFERENCE | 381 | MIT | Authentic Microsoft org repo under the MIT license, maintained by the ATG service account. No security concerns. Note that building the samples pulls in the GDK EULA. |
| [nullbrik/RageForge](https://github.com/nullbrik/RageForge) | REJECT_NONEXISTENT | - | - | The GitHub API returns 404 for nullbrik/RageForge with no rename redirect, and the owner's repo list has no such repo. This is likely an LLM hallucination. The similarly named GTA VI RPF9 tools are different, unvetted projects. |
| [VIRUXE/rage-cli](https://github.com/VIRUXE/rage-cli) | USABLE_WITH_AUDIT | 40 | Unlicense | Established owner account, active pure-Rust source, permissive Unlicense, external PRs merged. Release binaries are hand-uploaded and backed only by SHA256SUMS, not CI-built: usable as source after review. |
| [Kalmarv/rage-engine-formats](https://github.com/Kalmarv/rage-engine-formats) | USABLE_WITH_AUDIT | 1 | GPL-3.0 | Pure Rust source, no binaries, CI-driven releases; very new, almost no adoption, one maintainer, GPL-3.0 and PC GTA V only: an audited reference at most. |
| [dexyfex/CodeWalker](https://github.com/dexyfex/CodeWalker) | USABLE_WITH_AUDIT | 795 | none (no licence grant; `Notice.txt` keeps the copyright) | Authentic and widely used in GTA V modding, not malicious, but without an open-source licence its code is all rights reserved: read for understanding only. PC GTA V only and inactive for about 20 months. |
| [microsoft/DirectXShaderCompiler](https://github.com/microsoft/DirectXShaderCompiler) | TRUSTED_REFERENCE | 3717 | NCSA (LLVM Release License) | Authentic Microsoft org repo, very active (pushed 2026-12-07), official signed releases, permissive NCSA license. |
| [microsoft/DirectX-Specs](https://github.com/microsoft/DirectX-Specs) | TRUSTED_REFERENCE | 864 | CC BY 4.0 (docs), `LICENSE-CODE` (code) | Authentic Microsoft org repo with documentation only, an open license, and active updates. |
| [microsoft/DirectX-Headers](https://github.com/microsoft/DirectX-Headers) | TRUSTED_REFERENCE | 755 | MIT | Authentic Microsoft org repo, MIT, source only, actively maintained. |
| [microsoft/DirectX-Graphics-Samples](https://github.com/microsoft/DirectX-Graphics-Samples) | TRUSTED_REFERENCE | 6894 | MIT | Authentic Microsoft org repo, MIT, actively maintained. The release zips are official sample bundles. |
| [microsoft/DirectStorage](https://github.com/microsoft/DirectStorage) | TRUSTED_REFERENCE | 930 | MIT | Authentic Microsoft org repo, MIT, active, source and samples only. |
| [intel/xess](https://github.com/intel/xess) | TRUSTED_REFERENCE | 1034 | Intel Simplified Software License (October 2022: binary-only, redistribution without modification) | Authentic Intel org repo with official releases. The binaries are expected for a closed, binary-only SDK. Verify the Authenticode signatures on the DLLs before integration (done, §1). |
| [GPUOpen-Tools/radeon_gpu_analyzer](https://github.com/GPUOpen-Tools/radeon_gpu_analyzer) | TRUSTED_REFERENCE | 485 | MIT (the tree also has `EULA.txt` and `RGA_NOTICES.txt`) | Authentic AMD GPUOpen org repo with official installers. The installers/zips are expected first-party binaries. |
| [GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator](https://github.com/GPUOpen-LibrariesAndSDKs/D3D12MemoryAllocator) | TRUSTED_REFERENCE | 1067 | MIT | Authentic AMD GPUOpen org repo, MIT, actively maintained by AMD engineers. The single sample exe in bin/ is first-party; do not run it, just build from source. |
| [HansKristian-Work/vkd3d-proton](https://github.com/HansKristian-Work/vkd3d-proton) | TRUSTED_REFERENCE | 3090 | LGPL-2.1 | An authentic, widely used project from a well-known maintainer account (since 2016), actively developed, LGPL-2.1. |

## 5. Discovered references (by topic)

Found by the 2026-12-09 research; URL only unless a clone is listed in §2. Each entry gives the
trust class the research assigned (official-vendor, established-oss or community-unverified) and the
licence it reported.

### 5.1 PS5 HLE projects

- [SharpEmu (PS5 emulator, C#)](https://github.com/sharpemu/sharpemu) — established-oss,
  GPL-2.0-or-later. A second from-scratch PS5 HLE codebase next to KytyPS5. Useful as a reference
  for loader and HLE module structure and for its public per-title compatibility tracking.
- [Prosperity (formerly PS4Delta) PS4/PS5 LLE sandbox](https://github.com/Force67/prosperity) —
  established-oss, GPL-2.0. The closest public match to the native-execution model. CPU code runs
  directly on AMD64, the GPU is translated to SPIR-V, and games run with the user's own dumped
  system modules (LLE) instead of HLE reimplementations. A contrast case for the HLE-versus-LLE
  decision.

### 5.2 Xbox HLE projects

- [WinDurango (Xbox One ERA translation layer)](https://github.com/WinDurango/WinDurango) —
  established-oss, LGPL-3.0. The most established public precedent for running Xbox One (ERA) title
  binaries on Windows by reimplementing the console libraries instead of emulating hardware. A
  reference for the Xbox PE-import HLE path.
- [XValkyrie (Xbox One + Series X|S translation layer and shader
  translator)](https://github.com/sammwyy/xvalkyrie) — community-unverified, GPL-3.0. The
  architecture an Xbox translation layer needs: map the title EXE into a process, run its code
  natively, and reimplement imports such as d3d12_xs.dll, xgameruntime.dll and kernelx.dll on host
  D3D. It also translates Series shaders shipped as GPU machine code. A design reference only.
- [xboxoneresearch community wiki](https://github.com/xboxoneresearch/wiki) — community-unverified,
  licence not stated. Community documentation on the Xbox One/Series system OS, partitions and
  dev-mode environment. Background for Xbox OS/HLE behaviour. Use only as hints and verify
  everything.

### 5.3 AMD GPU performance

- [AMD GPUOpen RDNA Performance Guide](https://gpuopen.com/learn/rdna-performance-guide/) —
  official-vendor, licence not stated. Explains the wave32/wave64, LDS, export and memory behaviour
  that console shaders were tuned for. Helps predict which translated patterns will perform badly on
  Xe2.

### 5.4 AMD RDNA2 ISA

- [AMD RDNA 2 Instruction Set Architecture Reference Guide
  (PDF)](https://gpuopen.com/download/rdna2-shader-instruction-set-architecture.pdf) —
  official-vendor, licence not stated. The authoritative semantics and microcode encodings (chapters
  12 and 13) for every RDNA2 SALU/VALU/SMEM/VMEM/DS/export instruction, including ray-tracing BVH
  and DOT ops. Local copy: `docs/vendor/amd_rdna2_isa.pdf` (§3).
- [AMD Machine-Readable GPU ISA Specifications (XML, includes
  RDNA2)](https://gpuopen.com/machine-readable-isa/) — official-vendor, MIT. XML describing RDNA2
  instructions, encodings, operands and descriptions (`amdgpu_isa_rdna2.xml`), from which the
  decoder tables are generated instead of hand-typed. Licence verified first-hand on 2026-12-09:
  every XML's `<Document>` carries `<License>MIT</License>`,
  `<Sensitivity>AMD Public Use.</Sensitivity>` and an AMD 2026 copyright, and the zip has no
  separate LICENSE file (`security/DEPENDENCY_AUDIT.md` §5.4). Pinned in `config/deps.lock.json`
  (§1); fetch with `.venv/Scripts/python.exe -I tools/fetch_deps.py --only gpuopen` into
  `third_party/amd_isa_xml/`.
- [GPUOpen-Tools/isa_spec_manager (IsaDecoder
  API)](https://github.com/GPUOpen-Tools/isa_spec_manager) — official-vendor, MIT. AMD's C++ API for
  parsing the machine-readable ISA XML and decoding single instructions or whole shaders. Promoted
  here as the decoder's test-only oracle (§2.1).
- [ACO README-ISA.md (unofficial GCN/RDNA ISA
  errata)](https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/amd/compiler/README-ISA.md) —
  established-oss, MIT. Lists places where AMD's ISA PDFs are wrong and hardware hazards (for
  example v_sad_u32, and s_bfe_* writing SCC). Essential so the recompiler reproduces actual RDNA2
  behaviour, not the documented behaviour.
- [LLVM AMDGPU Backend User Guide (AMDGPUUsage)](https://llvm.org/docs/AMDGPUUsage.html) —
  established-oss, Apache-2.0 WITH LLVM-exception. Processor table for gfx1030-1036 (RDNA2),
  code-object, ELF note and kernel-descriptor formats, register-initialisation ABI and memory model.
  Needed to interpret shader-binary metadata and to cross-check ISA behaviour against a production
  assembler and disassembler.

### 5.5 AMD PM4 command packets

- [Linux amdgpu nvd.h (GFX10 PM4 packet
  definitions)](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/amd/amdgpu/nvd.h) —
  established-oss, MIT (amdgpu headers). AMD-authored PACKET3 opcode and field definitions for
  Navi/GFX10, which covers RDNA2. Use it to decode PM4 type-3 packets such as SET_SH_REG,
  SET_CONTEXT_REG, DRAW_INDEX_*, DISPATCH_*, RELEASE_MEM and ACQUIRE_MEM.
- [ROCm/hrx-system PM4 reference
  docs](https://github.com/ROCm/hrx-system/tree/main/docs/reference/amd/gpu/pm4) — official-vendor,
  Apache-2.0. Unusually detailed prose documentation of PM4 semantics: packet framing, WAIT_REG_MEM,
  RELEASE_MEM/EOP, ACQUIRE_MEM cache ops, COPY_DATA/WRITE_DATA, indirect buffers and
  execute-indirect, cross-referenced to PAL, Mesa and KFD.
- [UMR - AMD GPU Userspace Register Debugger (PM4/IB
  decoder)](https://gitlab.freedesktop.org/tomstdenis/umr) — established-oss, MIT. AMD-originated
  tool whose library decodes rings and indirect buffers into PM4 packets, with pointers to IBs and
  shaders. A reference implementation for a PM4 stream parser and register-name decoding.

### 5.6 AMD PM4 and shader compiler (Mesa)

- [Mesa src/amd (RADV, ACO, sid.h, ac_pm4,
  registers/gfx103.json)](https://gitlab.freedesktop.org/mesa/mesa/-/tree/main/src/amd) —
  established-oss, MIT. The best open reference for how RDNA2 (GFX10.3) PM4 streams are built and
  what the registers mean: sid.h packet opcodes, ac_pm4, ac_debug IB parsing, and the JSON register
  database gfx103.json. ACO is a production RDNA2 shader compiler that shows wave32/64, waitcnt and
  hazard handling.

### 5.7 Intel hybrid-CPU scheduling

- [Intel 'Optimizing Threading for Gaming
  Performance'](https://www.intel.com/content/www/us/en/developer/articles/technical/optimizing-threading-for-gaming-performance.html)
  — official-vendor, licence not stated. Intel's game-specific hybrid-CPU guidance: separate
  SIMD-heavy threads, raise priority for critical-path threads, and use EcoQoS or soft affinity for
  background threads. Relevant to mapping the console's 7-8 guest worker threads onto 4 Lion Cove
  P-cores plus 4 Skymont LP-E cores.
- [Intel 'Optimizing Software for x86 Hybrid Architecture' (doc
  348851)](https://cdrdv2-public.intel.com/818776/348851-optimizing-x86-hybrid-cpus.pdf) —
  official-vendor, licence not stated. Thread Director, EcoQoS and HighQoS semantics, Windows PPM
  SchedulingPolicy and power-throttling API behaviour on hybrid parts. Use it for a deterministic
  thread-placement policy on Lunar Lake.

### 5.8 Intel Xe2 GPU

- [intel/intel-graphics-compiler (IGC)](https://github.com/intel/intel-graphics-compiler) —
  official-vendor, MIT (with third-party notices). Intel's production shader compiler (the
  DXIL/SPIR-V to Xe2 path). Use it to understand SIMD16/SIMD32 selection, register pressure (128 vs
  256 GRF) and the patterns that compile poorly from translated RDNA2 shaders.
- [Intel oneAPI GPU Optimization Guide (2025.2) - Xe GPU
  Architecture](https://www.intel.com/content/www/us/en/docs/oneapi/optimization-guide-gpu/2025-2/intel-xe-gpu-architecture.html)
  — official-vendor, licence not stated. The only official Intel optimisation guide with an Xe2-LPG
  (Lunar Lake) column. It gives 8 Xe-cores and 64 vector engines, SIMD16/32 only (no SIMD8), a
  512-bit GRF, 128 KB SLM per Xe-core, 8 MB L3, and large-GRF mode halving occupancy. These numbers
  drive wave32/64 mapping and LDS sizing decisions.
- [Intel Arc A-series Graphics Gaming API Developer and Optimization
  Guide](https://www.intel.com/content/www/us/en/developer/articles/guide/arc-a-series-gaming-api-developer-optimization.html)
  — official-vendor, licence not stated. The newest official Intel D3D12 game-optimisation guide the
  research found. It covers PSO creation threading, descriptor-heap changes, barriers and resource
  placement. It targets Xe-HPG (Alchemist), not Xe2, so treat its advice as a baseline.
- [Xe2 and Lunar Lake GPU Deep Dive (Intel Tech Tour 2024
  PDF)](https://cdrdv2-public.intel.com/824434/2024_Intel_Tech%20Tour%20TW_Xe2%20and%20Lunar%20Lakes%20GPU.pdf)
  — official-vendor, licence not stated. Official Xe2-LPG facts for the Arc 140V: 8 Xe-cores, 8 RT
  units, 8 MB L2, native ExecuteIndirect, 3x vertex fetch and mesh shading, and a larger HiZ cache.
  Tells you which console-style GPU-driven rendering paths will be fast. Local copy:
  `docs/vendor/intel_xe2_lunarlake_gpu_techtour.pdf`.
- [Intel Graphics Open Source Programmer's Reference Manuals (latest:
  Alchemist)](https://www.intel.com/content/www/us/en/docs/graphics-for-linux/developer-reference/1-0/overview.html)
  — official-vendor, licence not stated. Hardware PRMs (command streamer, EU ISA, memory). There is
  no Xe2 or Lunar Lake PRM: the newest is the 2023 Alchemist/Arctic Sound-M platform. For Xe2
  specifics, fall back to IGC and the Mesa intel/compiler sources.
- [D3d12info (and D3d12infoDB) by Adam Sawicki](https://github.com/sawickiap/D3d12info) —
  established-oss, MIT. Lists every D3D12 cap: Work Graphs tier, Enhanced Barriers,
  GPUUploadHeapSupported, SM level, wave sizes and DXR tier. `hw_probe` queries the same caps itself
  (`src/gpu/caps.cpp`), so the tool is never run here. The public database is at
  d3d12infodb.boolka.dev.

### 5.9 CPU ISA differences (Zen 2 vs Lion Cove and Skymont)

- [AMD64 Architecture Programmer's Manual Vol. 3 (24594 r3.37) and Vol. 4
  (26568)](https://docs.amd.com/v/u/en-US/24594_3.37) — official-vendor, licence not stated. The
  authoritative definitions of AMD-only instructions a Zen 2 binary can contain: SSE4a
  EXTRQ/INSERTQ/MOVNTSS/MOVNTSD (Vol. 4), CLZERO, RDPRU, MONITORX/MWAITX and AMD CPUID leaves. These
  are needed to write exact binary-patch replacements for Lunar Lake.
- [AMD Software Optimization Guide for Family 17h Models 30h+ (Zen 2, pub.
  56305)](https://www.amd.com/system/files/TechDocs/56305.zip) — official-vendor, licence not
  stated. Zen 2 microarchitecture and instruction latency tables. Used to understand timing
  assumptions baked into console code, such as spin-wait and PAUSE behaviour and CCX cache topology,
  that differ on Lion Cove and Skymont.
- [Intel Software Development Emulator (SDE)
  10.13.1](https://www.intel.com/content/www/us/en/download/684897/intel-software-development-emulator.html)
  — official-vendor, licence not stated. Runs binaries under a custom CPUID (-cpuid_in) and emulated
  ISA, and can produce instruction-mix histograms. Use it to (1) find which non-Intel or unsupported
  opcodes a guest actually executes and (2) regression-test patched code paths.
- [Intel XED (X86 Encoder Decoder)](https://github.com/intelxed/xed) — official-vendor, Apache-2.0.
  Intel's reference x86 encoder and decoder with ISA-set and CPUID-feature tagging per instruction.
  It has an AMD datafiles directory, so a static scanner can tag every instruction in the guest
  .text by ISA extension and flag the ones Lunar Lake lacks.
- [InstLatx64 CPUID dumps (Lunar Lake 00B06D1, Zen 2)](https://github.com/InstLatx64/InstLatx64) —
  established-oss, licence not stated. Raw CPUID dumps for the exact host
  (GenuineIntel00B06D1_LunarLake_04_CPUID.txt) and for Zen 2 parts. Lets you build the
  guest-versus-host feature diff (SSE4a, CLZERO, RDPRU, MWAITX and others) and a CPUID-spoof table.
- [uops.info instruction latency and throughput tables](https://uops.info/table.html) —
  established-oss, licence not stated. Measured per-instruction latency, throughput and port data
  for Zen 2 and for Arrow Lake-P/E (Lion Cove/Skymont-family cores). Lunar Lake itself is not
  listed. Use it to check whether replacement sequences for AMD-only ops are cheap enough.

### 5.10 Static recompilation precedents

- [hedge-dev/UnleashedRecomp](https://github.com/hedge-dev/UnleashedRecomp) — established-oss,
  GPL-3.0. Best-known complete static-recomp port (Xbox 360 PPC). Why it worked: XenonRecomp codegen
  plus a per-game config, a hand-written renderer translation layer for D3D12 and Vulkan instead of
  GPU emulation, and all shaders converted ahead of time with XenosRecomp. That model fits the
  RDNA2-to-D3D12 problem.
- [hedge-dev/XenosRecomp (console shader binaries to HLSL to
  DXIL)](https://github.com/hedge-dev/XenosRecomp) — established-oss, MIT. A working template for
  offline console-GPU shader translation. It parses the shader container and reflection, maps ALU
  ops, emits HLSL with goto-free control flow (a while/switch on pc, flattened when simple), and
  compiles with DXC to DXIL. A direct blueprint for an RDNA2 ISA-to-HLSL/DXIL path.
- [ReXGlue SDK (Xbox 360 recompilation runtime and toolkit)](https://github.com/rexglue/rexglue-sdk)
  — established-oss, licence not stated. Turns the XenonRecomp approach into a reusable SDK and
  runtime (PPC to C++ ahead of time, kernel HLE derived from Xenia), with a CLI and API docs. A
  reference for packaging a generic per-title recompile, HLE runtime and SDK pipeline.
- [MarathonRecomp (Sonic '06 via XenonRecomp)](https://github.com/sonicnext-dev/MarathonRecomp) —
  established-oss, GPL-3.0. A second independent success with the same toolchain. Shows which parts
  of the XenonRecomp and UnleashedRecomp stack generalise across titles and which need per-game
  work.

### 5.11 x86 guest precedents

- [Cxbx-Reloaded (original Xbox, x86 guest HLE
  precedent)](https://github.com/Cxbx-Reloaded/Cxbx-Reloaded-legacy) — established-oss, GPL-2.0.
  Long-running x86-on-x86 console HLE. It executes guest x86 code directly on Windows and replaces
  kernel and XDK library calls with host implementations. The closest historical analogue to running
  a Zen 2 console binary on an Intel host.
- [XbSymbolDatabase (signature-based SDK function
  identification)](https://github.com/Cxbx-Reloaded/XbSymbolDatabase) — established-oss, MIT.
  Technique reference for finding statically linked SDK and library functions in a stripped console
  binary by byte-pattern signatures, so they can be redirected to HLE. Needed wherever the guest
  links engine or SDK code statically instead of importing it.

### 5.12 Asset streaming

- [DirectStorage 1.4 and Game Asset Conditioning Library 1.2 GA
  announcement](https://devblogs.microsoft.com/directx/directstorage-1-4-and-the-game-asset-conditioning-library-1-2-are-now-available/)
  — official-vendor, licence not stated. Zstd (RFC 8878) and GDeflate are both GA, with GPU Zstd
  decompression via an open-source compute shader and CPU fallback. GACL shuffle and BLER apply to
  BC textures. Use it to design console-pack to DirectStorage repacking on a UMA iGPU, where the
  CPU-versus-GPU decompression trade-off differs from dGPUs.

### 5.13 Direct3D 12 and HLSL

- [DirectX Agility SDK downloads and 1.621 retail announcement (Shader Model 6.10 /
  LinAlg)](https://devblogs.microsoft.com/directx/agility-sdk-1-621-retail-and-shader-model-6-10/) —
  official-vendor, licence not stated. Current retail D3D12 baseline (Agility 1.621, 2 Dec 2026). SM
  6.10 LinAlg Matrix, DebugBreak, GetGroupWaveIndex, variable groupshared, UAV-of-depth and a
  device-default PSDB for Advanced Shader Delivery. The landing page
  devblogs.microsoft.com/directx/directx12agility/ lists all versions.
- [Shader Model 6.9 retail: DXR 1.2 SER and OMM (Agility
  1.619)](https://devblogs.microsoft.com/directx/shader-model-6-9-retail-and-more/) —
  official-vendor, licence not stated. Retail release notes for Shader Execution Reordering
  (HitObject), Opacity Micromaps, long vectors and Advanced Shader Delivery APIs. Background for
  mapping RDNA2 BVH-intersect shader code onto DXR 1.2.
- [DirectX-Specs: Work Graphs (page)](https://microsoft.github.io/DirectX-Specs/d3d/WorkGraphs.html)
  — official-vendor, CC-BY-4.0. Spec for GPU-driven work expansion, a possible target for console
  GPU-driven dispatch chains. Intel Xe2 driver support was unconfirmed as of late 2025 (a
  third-party survey listed only RDNA3+ and Ampere+); this machine's driver reports Tier 1.0 (§6.3).
  Its memory-model sections are also the source for the B2 barrier rules (§7).
- [DirectX-Specs: Enhanced Barriers and GPU Upload Heaps
  (pages)](https://microsoft.github.io/DirectX-Specs/d3d/D3D12EnhancedBarriers.html) —
  official-vendor, CC-BY-4.0. Enhanced Barriers give the closest D3D12 analogue to the PM4
  ACQUIRE_MEM/RELEASE_MEM cache and sync model. GPU Upload Heaps (D3D12GPUUploadHeaps.html) give
  CPU-writable VRAM, which on a UMA Lunar Lake approximates the console's unified memory. Both are
  supported on this machine (§6.3, §6.9).
- [HLSL spec proposal 0035: LinAlg Matrix (SM
  6.10)](https://microsoft.github.io/hlsl-specs/proposals/0035-linalg-matrix) — official-vendor,
  MIT. Normative HLSL design for Thread, Wave and ThreadGroup matrix ops that replaced Cooperative
  Vectors (proposal 0029). Relevant if translated RDNA2 WMMA-style or packed-dot shader code should
  map to hardware matrix paths (Xe2 XMX).

### 5.14 Win32 scheduling and QoS

- [Win32 Quality of Service (EcoQoS) and
  SetThreadInformation(ThreadPowerThrottling)](https://learn.microsoft.com/en-us/windows/win32/procthread/quality-of-service)
  — official-vendor, licence not stated. Official QoS levels (High, Medium, Low, Utility, Eco) and
  the THREAD_POWER_THROTTLING_EXECUTION_SPEED ControlMask/StateMask pattern for steering guest
  threads toward P-cores or LP-E cores. Note that GetThreadInformation cannot read the value back.
- [Win32 CPU Sets](https://learn.microsoft.com/en-us/windows/win32/procthread/cpu-sets) —
  official-vendor, licence not stated. GetSystemCpuSetInformation (EfficiencyClass per core) and
  SetThreadSelectedCpuSets, the recommended soft-affinity mechanism for pinning frame-critical guest
  threads to the 4 Lion Cove cores.
- [Microsoft GDK: Game Performance in Hybrid CPU
  Environments](https://docs.xbox.com/build/gdk-and-engines/guides/hybrid-cpu-performance) —
  official-vendor, licence not stated. Microsoft's 2026 guidance with sample code. Let critical
  threads float across 3-4 or more cores and restrict them to P-cores only when there are at least 3
  P-cores. Spin briefly before WaitForSingleObject, use about 2%-of-frame job sizes with work
  stealing, and avoid long spin locks.

### 5.15 Frame pacing and capture

- [Intel PresentMon (capture and analysis)](https://github.com/GameTechDev/PresentMon) —
  official-vendor, MIT. Frame-time and latency capture: CPU-start-based 2.x metrics, GPUBusy/GPUWait
  and display timings. v2.6.0 added D3D12 PSO-compilation metrics via ETW (count, duration, busy %),
  which suits measuring shader and PSO stutter. v2.6.1 is the pinned build input here (§2.1).
- [PIX on Windows (2612.02)](https://devblogs.microsoft.com/pix/pix-2612-02/) — official-vendor,
  licence not stated. Official D3D12 GPU capture, timing and debug tool with day-one support for
  Agility 1.621. The main GPU profiler to use now that Intel GPA is end-of-life (2025.1 was the
  final release; downloads were to be withdrawn in 2026).
- [DXGI flip model, tearing/VRR and waitable swap chain
  docs](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/for-best-performance--use-dxgi-flip-model)
  — official-vendor, licence not stated. Official present-path rules: FLIP_DISCARD,
  ALLOW_TEARING/VRR, and GetFrameLatencyWaitableObject
  (learn.microsoft.com/.../nf-dxgi1_3-idxgiswapchain2-getframelatencywaitableobject) for pacing a
  guest that expects console vsync and flip semantics.

### 5.16 PSO and shader caching

- [DirectX-Specs: D3D12 Shader Cache APIs (D3DSCache for mapping layers) and Advanced Shader
  Delivery](https://microsoft.github.io/DirectX-Specs/d3d/ShaderCache.html) — official-vendor,
  CC-BY-4.0. Microsoft's API for persisting expensive translated shaders. It explicitly cites
  'mapping layers built on top of D3D12' as the use case. Related specs:
  ShaderCacheRegistrationAPI.md (SODB/PSDB), DeviceDefaultPSDB.html and
  D3D12DeviceCacheStatistics.md (per-PSO creation stats).
- [Unreal Engine PSO Precaching and Bundled PSO Cache
  docs](https://dev.epicgames.com/documentation/unreal-engine/pso-precaching-for-unreal-engine) —
  official-vendor, licence not stated. Production-proven strategy against PSO stutter: async
  precompile, a small bundled cache for global PSOs, and a loading screen gated on outstanding
  compiles. Many PS5 and Xbox titles are UE-based, so this also explains the guest's own PSO
  patterns. Related page: 'Generating a State Object Database for Advanced Shader Delivery'.

### 5.17 Translation layers

- [microsoft/D3D12TranslationLayer](https://github.com/microsoft/D3D12TranslationLayer) —
  official-vendor, MIT. Microsoft's own library for mapping higher-level graphics work onto D3D12:
  residency, deferred destruction, batching, resource-state tracking and descriptor management. A
  proven skeleton for the console-GPU-to-D3D12 runtime side.

### 5.18 RAGE file formats (context only)

- [Sollumz (GTA V asset formats for Blender)](https://github.com/Sollumz/Sollumz) — established-oss,
  GPL-3.0. Open GPL implementation of GTA V resource formats (ydr, yft, ybn, ydd, ycd, ymap, ytyp,
  in XML/CodeWalker interchange). A readable, independently written format reference that
  complements CodeWalker.
- [gtamods wiki: RPF archive and GTA V file formats](https://gtamods.com/wiki/RPF_archive) —
  community-unverified, licence not stated. Long-standing community wiki. It lists RPF version
  magics (RPF7 = GTA V, RPF8 = RDR2, RPF9 = GTA VI) and links GTA V resource pages. Note it has no
  structural detail for RPF7 or RPF8, so CodeWalker remains the practical reference.
- [citizenfx/fivem (rage-formats-x, vfs-impl-rage), owned by
  Take-Two](https://github.com/citizenfx/fivem) — official-vendor, Rockstar Games Creator Platform
  License (proprietary; some files LGPL). Rockstar-owned source with RAGE structure headers (pgBase,
  rmcDrawable, fragType, phBound, gtaDrawable) and an RPF VFS for GTA V (five) and RDR2 (rdr3).
  Clean-room caution: the licence restricts use and reading it may taint clean-room code, so use it
  only for legal and architecture context.

### 5.19 Legal risk

- [GitHub DMCA notices from Take-Two against VIctory/xcl (Dec
  2026)](https://github.com/github/dmca/blob/master/2026/12/2026-12-01-take-two-6.md) —
  official-vendor, licence not stated. Legal-risk signal for this project. On 2026-12-01 Take-Two
  had Marvisak/VIctory and its fork network of about 2.7k repos disabled. xcl-dev/xcl was blocked on
  2026-12-03, and about 21 Take-Two notices were filed on Dec 1-3.

### 5.20 Loaders, patching and binary analysis

- [LIEF (Library to Instrument Executable Formats)](https://github.com/lief-project/LIEF) —
  established-oss, Apache-2.0. One API to parse and modify both ELF (PS5-derived) and PE (Xbox)
  images: sections, relocations, imports and exports, and adding segments. Speeds up building the
  loader, relocator and patch-injection tooling.
- [Microsoft Detours](https://github.com/microsoft/Detours) — official-vendor, MIT. Microsoft's PE
  function-interception library. Use it to redirect guest imports and inlined thunks to HLE
  implementations and to insert trampolines when patching unsupported instructions in place.
- [DynamoRIO](https://github.com/DynamoRIO/dynamorio) — established-oss, licence not stated. Runtime
  binary instrumentation on Windows x64. A fallback and discovery tool: trap and emulate AMD-only
  opcodes that static analysis missed (for example SSE4a in JIT or self-modifying code), and trace
  coverage to confirm static patches.
- [Ghidra](https://github.com/NationalSecurityAgency/ghidra) — established-oss, Apache-2.0.
  Scriptable static analysis (x86-64 and ELF/PE loaders, P-code IR) for finding function boundaries,
  jump tables and AMD-only instruction sites, and for scripting patch generation. A free alternative
  to the listed lifters.
- [Microsoft PE Format
  specification](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format) — official-vendor,
  licence not stated. The authoritative PE/COFF layout: headers, sections, base relocations,
  import/export/TLS/exception (.pdata) directories. The .pdata unwind data gives reliable function
  boundaries for static analysis of Xbox title EXEs.

## 6. Fact checks

Claims the project relies on were checked on 2026-12-09 against the sources listed with each entry,
primary sources where they exist (full text and every source:
`docs/research/2026-12-09_reference_audit.json`, key `facts`). Verdicts are CONFIRMED or
PARTIAL (true only with the corrections given). Lines marked **Update** record later measurements on
this machine.

### 6.1 GTA VI

- **Release date** — CONFIRMED. Released 19 November 2026 at midnight local time in all regions. It
  was delayed twice: from 2025 to 26 May 2026 (announced May 2025), then to 19 Nov 2026 (announced 6
  Nov 2025). Sources:
  <https://www.rockstargames.com/newswire/article/ak3ak31a49a221/grand-theft-auto-vi-is-now-set-to-launch-november-19-2026> ·
  <https://www.rockstargames.com/newswire/article/258aa538o412ok/grand-theft-auto-vi-is-now-coming-may-26-2026>
- **Platforms** — CONFIRMED. PlayStation 5 (with PS5 Pro enhancements: PSSR and RT shadows) and Xbox
  Series X|S only. No PS4 or Switch 2 version. Rockstar says the target is 30 fps. Sources:
  <https://support.rockstargames.com/articles/4QfG4FmZCf5W1gS8jy4UVT/grand-theft-auto-vi-platform-editions-and-versions> ·
  <https://www.rockstargames.com/VI>
- **PC version** — PARTIAL. As of 2026-12-09, Rockstar and Take-Two have made no formal PC
  announcement, date or specs. Take-Two's GitHub DMCA notice of 2026-12-01 says leaked Xbox/PS5
  builds (from about 20 Nov 2026) are being recompiled into 'an unauthorized, functioning PC build
  ... prior to Take-Two's commercial release', which the press reads as implicit confirmation. A Q1
  2027 PC window (GamesBeat, four unnamed sources) is unconfirmed. On the 9 Nov 2026 earnings call,
  Take-Two said PC news would come from Rockstar. Sources:
  <https://raw.githubusercontent.com/github/dmca/master/2026/12/2026-12-01-take-two.md> ·
  <https://www.tweaktown.com/news/114580/grand-theft-auto-6-pc-and-physical-disc-news-will-come-from-rockstar-confirms-take-two/index.html>

### 6.2 Core Ultra 7 258V (CPU)

- **Core configuration** — CONFIRMED. 8 cores (4 P + 4 LP-E) and 8 threads. ARK lists
  Hyper-Threading: No. Tested on this machine: CPUID leaf 0x1A gives LP0-3 = Core (0x40) and LP4-7 =
  Atom (0x20), and GetLogicalProcessorInformationEx reports the SMT flag as 0 on every core.
  Sources:
  <https://www.intel.com/content/www/us/en/products/sku/240957/intel-core-ultra-7-processor-258v-12m-cache-up-to-4-80-ghz/specifications.html> ·
  <https://cdrdv2-public.intel.com/824443/2024_Intel_Tech%20Tour%20TW_Lunar%20Lake%20Architecture%20Session%20Highlights-3.pdf>
- **Clocks** — CONFIRMED. P-core max turbo 4.8 GHz, LP E-core max turbo 3.7 GHz, base clock 2.2 GHz
  for both P and LP-E cores. Integrated GPU max dynamic frequency 1.95 GHz. Source: Intel ARK (URL
  above).
- **Power** — CONFIRMED. Processor Base Power 17 W, Maximum Turbo Power 37 W, Minimum Assured Power
  8 W. Some third-party sites list 30 W, which is wrong; ARK says 37 W. Source: Intel ARK (URL
  above).
- **Cache sizes** — CONFIRMED. 12 MB L3 ('Smart Cache') shared only by the 4 P-cores, plus 2.5 MB
  (2,560 KB) L2 per Lion Cove core. The 4 Skymont LP-E cores share a 4 MB L2, which is their
  last-level cache; they have no access to the L3. There is also an 8 MB memory-side cache in front
  of DRAM, aimed at the SoC/IO/NPU, and the GPU has its own separate 8 MB L2. On this machine,
  GetSystemCpuSetInformation reports LastLevelCacheIndex 0 for the P-cores and 4 for the E-cores.
  Sources:
  <https://cdrdv2-public.intel.com/824443/2024_Intel_Tech%20Tour%20TW_Lunar%20Lake%20Architecture%20Session%20Highlights-3.pdf> ·
  <https://hc2024.hotchips.org/assets/program/conference/day1/56_HC2024.Intel.AGihon.final.pdf> ·
  <https://old.chipsandcheese.com/2024/09/27/lion-cove-intels-p-core-roars/>
- **ISA extensions** — CONFIRMED. Supported: AVX2, FMA, AVX-VNNI, SHA (SHA-NI), plus AVX-IFMA,
  AVX-VNNI-INT8, AVX-VNNI-INT16, AVX-NE-CONVERT, CMPccXADD, SHA512, SM3, SM4, GFNI, VAES and
  VPCLMULQDQ. Not supported: AVX-512, AMX and AVX10. Evidence from this machine: CPUID leaf 7.0 has
  SHA=1 and AVX512F/BW/VL=0, leaf 7.1 has AVX-VNNI=1, SHA512/SM3/SM4=1 and AVX10=0. SHA256RNDS2 and
  VEX VPDPBUSD ran; a ZMM VADDPS raised 0xC000001D (illegal instruction). Sources: Intel ARK ·
  <https://gcc.gnu.org/onlinedocs/gcc/x86-Options.html> ·
  <https://cdrdv2-public.intel.com/922690/319433-062-architecture-instruction-set-extensions-programming-reference.pdf>
- **SSE4a (EXTRQ/INSERTQ)** — CONFIRMED not supported. CPUID 0x80000001 ECX bit 6 (SSE4A) is 0 on
  this 258V. Running EXTRQ xmm0,8,0 (66 0F 78 C0 08 00) and INSERTQ xmm0,xmm1 (F2 0F 79 C1) each
  raised STATUS_ILLEGAL_INSTRUCTION 0xC000001D. SSE4a is AMD-only and has never been implemented on
  Intel CPUs. Sources: <https://kib.kiev.ua/x86docs/AMD/AMD-CPUID-Spec/25481-r2.21.pdf> ·
  <https://learn.microsoft.com/en-us/cpp/intrinsics/mm-extract-si64-mm-extracti-si64?view=msvc-170>

### 6.3 Arc 140V (GPU)

- **Configuration** — CONFIRMED. 8 Xe2 cores with 64 vector engines (512-bit), 64 XMX engines
  (2048-bit, 8 per Xe-core), 8 ray tracing units, 8 samplers, 2 geometry pipelines, 4 pixel backends
  and 8 MB L2. That is 1024 FP32 lanes. TechPowerUp's '128 XMX/EUs' counts the old 8-wide EUs and is
  not the real XMX count. Sources:
  <https://cdrdv2-public.intel.com/824434/2024_Intel_Tech%20Tour%20TW_Xe2%20and%20Lunar%20Lakes%20GPU.pdf> ·
  <https://www.techpowerup.com/gpu-specs/arc-140v-mobile.c4314>
- **Clock and throughput** — CONFIRMED. 1.95 GHz on the 258V (2.05 GHz on the 288V). FP32 is about
  3.99 TFLOPS, worked out as 1024 lanes x 2 FLOP x 1.95 GHz; Intel does not publish this on ARK, and
  TechPowerUp gives 3.994. INT8 XMX is 64 TOPS on the 258V per ARK ('GPU Peak TOPS (Int8): 64').
  Intel's 67 TOPS figure is for the top SKU at 2.05 GHz. Platform total is 115 TOPS on the 258V (NPU
  47). Sources: Intel ARK · Intel Tech Tour Xe2 PDF (above).
- **DirectX 12 Ultimate, mesh shaders, DXR** — CONFIRMED. ARK lists DirectX 12.2. Queried on this
  258V (Arc 140V, PCI ID 8086:64A0, driver 32.0.101.8860, OS D3D12 runtime 10.0.26100.10032):
  MaxSupportedFeatureLevel 12_2, RaytracingTier 1.1, MeshShaderTier 1, SamplerFeedbackTier 1.0,
  WaveOps with lanes 16-32, EnhancedBarriers TRUE, WaveMMATier not supported. Sources: Intel ARK ·
  <https://microsoft.github.io/DirectX-Specs/d3d/D3D12_FeatureLevel12_2.html>
- **Highest Shader Model** — PARTIAL. With the OS D3D12 runtime and driver 32.0.101.8860, asking for
  SM 6.9 returns HighestShaderModel = 6.8, and a 6.10 request is rejected with E_INVALIDARG.
  Microsoft's SM 6.9 retail table (Agility 1.619) lists only Arc B-Series for Intel's SM 6.9
  features; the SM 6.10 table (Agility 1.621) lists 'Core Ultra 200V series' for LinAlg, Group Wave
  Index and Variable GroupShared only with Intel Graphics Beta Feature Driver 32.0.101.9261 (2 Dec
  2026). **Update:** with the Agility SDK 1.621 runtime loaded next to the executable (D3D12Core
  1.621.0.0), the same mainline driver reports SM 6.10 and runs cs_6_6, cs_6_8, cs_6_9 and cs_6_10
  kernels (`config/hardware_profile.json`, `gpu.shader_model_verification`), and cs_6_10
  `[GroupSharedLimit]` round trips succeed at 40,960 and 49,152 bytes (`hw_probe --only phase1`,
  2026-12-10, `docs/PHASE1_DESIGN.md` wave-2 notes). LinAlg was not tested. Sources:
  <https://devblogs.microsoft.com/directx/shader-model-6-9-retail-and-more/> ·
  <https://devblogs.microsoft.com/directx/agility-sdk-1-621-retail-and-shader-model-6-10/> ·
  <https://www.intel.com/content/www/us/en/download/934191/Intel-Graphics-Beta-Feature-Driver.html>
- **Work Graphs** — PARTIAL. On this Arc 140V with driver 32.0.101.8860,
  D3D12_FEATURE_D3D12_OPTIONS21 reports WorkGraphsTier = 10 (Tier 1.0) and ExecuteIndirectTier 1.0.
  No Microsoft or Intel support table or release note documents Intel Work Graphs support:
  Microsoft's SM 6.9, 1.620 and 1.621 posts don't mention it, and MJP's 2025 'Ten Years of D3D12'
  said Intel had none. The driver reports Tier 1.0, but it is undocumented and unbenchmarked; no
  code here uses Work Graphs. Sources: <https://devblogs.microsoft.com/directx/d3d12-work-graphs/> ·
  <https://therealmjp.github.io/posts/ten-years-of-d3d12/> ·
  <https://devblogs.microsoft.com/directx/agilitysdk-1-620-retail-and-1-722-preview/>

### 6.4 Console hardware and memory bandwidth

- **PS5 GPU and memory** — CONFIRMED. Sony's official figure is 'up to 2.23 GHz (10.3 TFLOPS)', with
  16 GB GDDR6 on a 256-bit bus at 448 GB/s. 36 CUs x 64 x 2 x 2.23 GHz = 10.28 TF. The 36 CU count
  comes from Cerny's 'Road to PS5' talk, not Sony's spec table. Sources:
  <https://blog.playstation.com/archive/2020/03/18/unveiling-new-details-of-playstation-5-hardware-technical-specs/> ·
  <https://blog.playstation.com/2020/09/16/playstation-5-launches-in-november-starting-at-399-for-ps5-digital-edition-and-499-for-ps5-with-ultra-hd-blu-ray-disc-drive/>
- **PS5 CPU** — CONFIRMED. AMD Ryzen Zen 2, 8 cores / 16 threads, variable frequency up to 3.5 GHz.
  Source: PlayStation Blog 2020-09-16 (above).
- **Xbox Series X and S** — CONFIRMED. Series X: 52 CUs @ 1.825 GHz = 12.15 TF (Microsoft says '12
  TFLOPS'), with 16 GB GDDR6 on a 320-bit bus. Bandwidth is split: 10 GB at 560 GB/s and 6 GB at 336
  GB/s. CPU is 8 cores at 3.8 GHz (3.6 GHz with SMT). Series S: 4 TFLOPS from 20 CUs @ 1.565 GHz,
  with 10 GB memory (8 GB at 224 GB/s and 2 GB at 56 GB/s). Sources:
  <https://news.xbox.com/en-us/2020/03/16/xbox-series-x-tech/> ·
  <https://www.xbox.com/en-US/consoles/xbox-series-s>
- **Lunar Lake memory bandwidth** — CONFIRMED. 8533 MT/s x 16 bytes = 136.5 GB/s peak theoretical.
  ARK lists LPDDR5X-8533 and 2 memory channels but gives no bandwidth number; the 136.5 GB/s figure
  is calculated. Sources: Intel ARK ·
  <https://hc2024.hotchips.org/assets/program/conference/day1/56_HC2024.Intel.AGihon.final.pdf>

### 6.5 Direct3D 12 SDKs and shader models

- **Agility SDK 1.621.0** — CONFIRMED. NuGet Microsoft.Direct3D.D3D12 1.621.0 was published
  2026-12-01 (UTC); the blog announced it 2026-12-02. D3D12SDKVersion is 621, shipped with DXC
  1.10.2611. Headline features: Shader Model 6.10 to retail (LinAlg Matrix, DebugBreak, Triangle
  Object Positions / Cluster ID / ALLOW_CLUSTERS, Group Wave Index, Variable GroupShared Memory);
  UAVs of depth/stencil to retail; Advanced Shader Delivery device-wide default explicit PSDBs.
  Sources:
  <https://devblogs.microsoft.com/directx/agility-sdk-1-621-retail-and-shader-model-6-10/> ·
  <https://www.nuget.org/packages/Microsoft.Direct3D.D3D12/1.621.0>
- **Shader Model 6.9 retail** — CONFIRMED. SM 6.9 has been retail since Agility SDK 1.619.0 (NuGet
  2026-02-24, blog 2026-02-26) with DXC v1.9.2602. It includes long vectors, 16-bit float specials,
  required 16/64-bit ops, and DXR 1.2 (OMM and SER). Sources:
  <https://devblogs.microsoft.com/directx/shader-model-6-9-retail-and-more/> ·
  <https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.9.2602>
- **Shader Model 6.10 in DXC 1.10.2611.19** — CONFIRMED retail. GitHub release v1.10.2611 ('DX
  Compiler Release for November 2026', 2026-12-02, not a prerelease) 'adds production support for
  Shader Model 6.10'. NuGet Microsoft.Direct3D.DXC 1.10.2611.19 is a non-preview version. The SM
  6.10 preview ran from 1.10.2605.2 (2026-04-27, Agility 1.720-preview) to 1.10.2605.37. Sources:
  <https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.10.2611> ·
  <https://www.nuget.org/packages/Microsoft.Direct3D.DXC/1.10.2611.19>
- **Cooperative vectors and LinAlg support** — PARTIAL. Cooperative Vectors never reached retail: a
  preview in SM 6.9 (Agility 1.717.0-preview, May 2025), deprecated in the SM 6.9 retail release and
  'fully removed' from DXC in 1.10.2605.2. LinAlg Matrix replaced it and is retail in SM 6.10 /
  Agility 1.621. Microsoft's support table lists the Core Ultra 200V series (this GPU) only through
  Intel's Graphics Beta Feature Driver 32.0.101.9261 (2026-12-02), not a mainline WHQL release; the
  OS runtime here (driver 32.0.101.8860) rejects the LINEAR_ALGEBRA_SUPPORT query with E_INVALIDARG
  (not re-queried with the Agility 1.621 runtime). Sources:
  <https://devblogs.microsoft.com/directx/agility-sdk-1-621-retail-and-shader-model-6-10/> ·
  <https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.10.2605.2>

### 6.6 DirectStorage

- **DirectStorage 1.4.0 release and features** — CONFIRMED. Previews: 1.4.0-preview1 (2026-03-09,
  announced at GDC) and preview2 (2026-06-16). Final 1.4.0 was published on NuGet 2026-11-24 and
  announced on the DirectX blog 2026-12-01, together with GACL 1.2. Features: built-in CPU and GPU
  Zstd decompression (DSTORAGE_COMPRESSION_FORMAT_ZSTD) using Microsoft's open-source compute
  shader, with automatic CPU fallback on some GPUs. Zstd only works on queues made with the new
  IDStorageFactory1::CreateQueue1 that declare ZSTD. GDeflate is still fully supported, not
  deprecated, and has lower decode latency. DSTORAGE_SDK_VERSION is 400. Sources:
  <https://devblogs.microsoft.com/directx/directstorage-1-4-and-the-game-asset-conditioning-library-1-2-are-now-available/> ·
  <https://devblogs.microsoft.com/directx/directstorage-1-4-release-adds-support-for-zstandard/> ·
  <https://www.nuget.org/packages/Microsoft.Direct3D.DirectStorage/1.4.0>
- **Windows requirements** — PARTIAL. The 1.4 materials don't restate OS requirements. Microsoft's
  standing DirectStorage requirements: Windows 10 version 1909 or later (same as the Agility SDK);
  Windows 11 adds the optimized storage stack and BypassIO (NVMe, stornvme.sys driver only). GPU
  decompression needs a DX12 GPU with SM 6.0 (DX12 Ultimate recommended). Sources:
  <https://devblogs.microsoft.com/directx/directstorage-api-available-on-pc/> ·
  <https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/bypassio>

### 6.7 Intel XeSS

- **XeSS SDK 3.0.x** — CONFIRMED. Versions: v3.0.0 (2026-03-09) added 3x/4x Multi-Frame Generation
  for Intel Arc GPUs; v3.0.1 (2026-04-17) and v3.0.2 (2026-07-24, XeLL 1.3.2.10) followed.
  Components: XeSS-SR, XeSS-FG (including MFG) and XeLL. SR runs on D3D12 (Iris Xe or later, or
  other vendors with SM 6.4 + DP4a), D3D11 (Arc only) and Vulkan 1.1; FG and XeLL are D3D12 only. FG
  requires XeLL (1.3.0 or later) and does not need XMX. Licence: Intel Simplified Software License
  (Oct 2022), binary-only, redistribution allowed without modification, no reverse engineering or
  decompilation. Sources: <https://github.com/intel/xess/releases> ·
  <https://github.com/intel/xess/blob/main/doc/xess_fg_developer_guide_english.md> ·
  <https://github.com/intel/xess/blob/main/LICENSE.txt>

### 6.8 Console emulation status (late 2026)

- **PS5** — PARTIAL. shadPS4 is PS4-only (an 'Initial PS5 support' PR was closed 2 May 2026), and it
  is active with v0.21 out 30 Oct 2026. The original InoriRus/Kyty ('PS4 & PS5 emulator') has had no
  pushes since May 2024. KytyPS5 (GPL-2.0, pushed 2026-12-04) is a 'PS5 translation layer' that
  boots many commercial PS5 games with very uneven compatibility; SharpEmu also boots commercial
  titles. Games need decrypted dumps from jailbroken consoles. Sources:
  <https://github.com/KytyPS5/KytyPS5> · <https://github.com/sharpemu/sharpemu> ·
  <https://github.com/shadps4-emu/shadPS4>
- **Xbox Series X|S** — PARTIAL. There is no public way to decrypt retail XVC/XVD packages.
  ScarlettX (a clean-room HLE layer) lists 'Encrypted retail XVC/XVD decryption' at 0% and tests
  only on an unencrypted commercial title. Other early projects work only with unencrypted or leaked
  builds. Sources: <https://github.com/Freminet/ScarlettX> ·
  <https://raw.githubusercontent.com/github/dmca/master/2026/12/2026-12-01-take-two.md>

### 6.9 Lunar Lake memory model

- **UMA and CacheCoherentUMA** — PARTIAL (the claim that CacheCoherentUMA is TRUE is refuted). The
  memory is shared (on-package LPDDR5X, with the 8 MB memory-side cache in front of it). Queried on
  this 258V (driver 32.0.101.8860): D3D12_FEATURE_DATA_ARCHITECTURE1 reports UMA = TRUE,
  CacheCoherentUMA = FALSE, IsolatedMMU = TRUE, TileBasedRenderer = FALSE. DXGI reports
  DedicatedVideoMemory 128 MB (carve-out) and SharedSystemMemory of about 27.4 GB. Sources:
  <https://hc2024.hotchips.org/assets/program/conference/day1/56_HC2024.Intel.AGihon.final.pdf> ·
  <https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_architecture1>
- **GPU Upload Heaps** — CONFIRMED. On this machine,
  D3D12_FEATURE_DATA_D3D12_OPTIONS16.GPUUploadHeapSupported = TRUE (and DynamicDepthBiasSupported =
  TRUE) with the OS runtime and driver 32.0.101.8860. GPU Upload Heaps have been retail since
  Agility SDK 1.613. Sources: <https://devblogs.microsoft.com/directx/directx12agility/> ·
  <https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_feature_data_d3d12_options16>

### 6.10 Windows scheduling APIs

- **SetThreadSelectedCpuSets** — CONFIRMED. Sets the thread's selected CPU Sets, overriding the
  process default; passing NULL with count 0 clears it back to the process default. It needs
  THREAD_SET_LIMITED_INFORMATION access, cannot fail with valid parameters, and requires Windows 10
  / Server 2016. Intel's guidance treats CPU Sets as soft affinity, which the OS can override (for
  example when a CPU set is parked), unlike hard SetThreadAffinityMask. Sources:
  <https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadselectedcpusets> ·
  <https://www.intel.com/content/www/us/en/developer/articles/technical/optimizing-threading-for-gaming-performance.html>
- **EfficiencyClass semantics** — CONFIRMED. Microsoft: 'CPU Sets with higher numerical values of
  this field have home processors that are faster but less power-efficient.' On this 258V,
  GetSystemCpuSetInformation and GetLogicalProcessorInformationEx both report EfficiencyClass 1 for
  LP0-3 (P-cores) and 0 for LP4-7 (LP-E cores). CPU Set IDs are 256-263. SchedulingClass is 1 or 2
  on the P-cores and 0 on the E-cores. The values are relative, so don't hard-code them. Sources:
  <https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-system_cpu_set_information> ·
  <https://www.intel.com/content/www/us/en/developer/articles/guide/12th-gen-intel-core-processor-gamedev-guide.html>
- **ThreadPowerThrottling (EcoQoS)** — CONFIRMED. Uses THREAD_POWER_THROTTLING_STATE (Version =
  THREAD_POWER_THROTTLING_CURRENT_VERSION). ControlMask = StateMask =
  THREAD_POWER_THROTTLING_EXECUTION_SPEED gives EcoQoS (LowQoS before Windows 11). ControlMask =
  EXECUTION_SPEED with StateMask = 0 gives HighQoS. Both 0 lets the system manage it with
  heuristics. EcoQoS should not be used for foreground or performance-critical work. Sources:
  <https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadinformation> ·
  <https://learn.microsoft.com/en-us/windows/win32/procthread/quality-of-service>
- **Intel Thread Director interaction** — CONFIRMED. Thread Director sends hardware classification
  and feedback hints to the OS, and Windows makes the final placement decision. Thread Director
  hints apply among threads of the same or lower QoS and priority. EcoQoS threads go to E-cores
  depending on PPM policy. On Lunar Lake the default is to run on one E-core first, spread across
  the E-cores for multithreaded work, and move to P-cores on demand. Intel advises soft affinity or
  EcoQoS over hard affinity. Sources:
  <https://cdrdv2-public.intel.com/824511/2024_Intel_Tech%20Tour%20TW_Lunar%20Lake%20Power%20Management%20and%20Thread%20Director%20Innovations.pdf> ·
  <https://cdrdv2-public.intel.com/818776/348851-optimizing-x86-hybrid-cpus.pdf>

## 7. Sources behind Phase 1 implementation decisions

Primary sources for the fixes and design limits recorded in the integration notes at the top of
`docs/PHASE1_DESIGN.md`. Line numbers refer to the pinned or quarantined third-party trees named in
each row.

| Topic | Source | Used for |
|---|---|---|
| PresentData deferral | PresentMon v2.6.1 `PresentData/PresentMonTraceConsumer.cpp` (commit `95d0312a`): `UpdateReadyCount` :2536-2558, `DequeuePresentEvents` :3626-3640, `WaitingForFlipFrameType` :2218-2221 / :1417-1466, `WaitingForFrameId` :3565-3577 / :2357-2408, stale-deferral rule :2455-2467, `ProcessStop` :2861-2886, first-present discard :2180-2189 | end-of-trace release in `src/capture/pm_adapter/pm_session.cpp` |
| ETW session end | Microsoft Learn: `CloseTrace` (`ERROR_CTX_CLOSE_PENDING`: no new events after the call); `EVENT_TRACE_PROPERTIES.FlushTimer` (0 = 1 s flush for real-time sessions) | capture drain at stop |
| Last present displayed | Microsoft Learn: "DXGI flip model" (`GetLastPresentCount` = `DXGI_FRAME_STATISTICS.PresentCount`); `IDXGISwapChain::GetFrameStatistics` remarks (`DwmFlush` on hardware flip-queue systems); `DwmFlush` in the SDK's `um/dwmapi.h` | refrender teardown wait |
| XeLL | `xell_developer_guide_english.md` (Integration Checklist, Frame Limiter, Markers, Requirements); `xell.h`:88-91 (`minimumIntervalUs`), :214 (`m_sim_start_ts` in ns), :230-236 (`xellGetFramesReports` is "for debugging purpose") | frame cap through XeLL; report attribution |
| D3D barriers and memory model | microsoft/DirectX-Specs `d3d/WorkGraphs.md` (read-only quarantine copy, commit `67433135`): :4417 relaxed model, :4429-4431 group and device scopes only, :4433 `GROUP_SYNC` only in group-uniform flow control, :4499-4501 `AllMemoryBarrierWithGroupSync` definition; Microsoft Learn `AllMemoryBarrierWithGroupSync` remarks | `b2_backend` scheduler and LDS sync points |
| NaN bits | Microsoft Learn "Floating-point rules (Direct3D 11)" (NaN bit pattern unspecified); RDNA2 ISA guide (`docs/vendor/amd_rdna2_isa.pdf`) §3.5 p.15, §12.8, V_LOG_F32 p.140, V_SQRT_F16 p.146; IEEE 754-2008 §6.2.3 | B2 NaN rule |
| Variable groupshared memory | microsoft/hlsl-specs `proposals/0049-variable-groupshared-memory.md` (read-only quarantine copy, commit `47563f7f`): Introduction (32 KB default limit for compute), Validation (`GroupSharedLimit`; the runtime may still reject usage above the device limit) | `hw_probe --only phase1` groupshared probe; B2 emitter picks cs_6_6 up to 32 KiB and cs_6_10 with `[GroupSharedLimit]` above |
| Wave index within a group | microsoft/hlsl-specs `proposals/0048-group-wave-index.md` (same commit), Motivation: `SV_GroupIndex / WaveGetLaneCount()` is not guaranteed to give the wave index | B2 emitter takes each wave's index from a groupshared counter |

## 8. Local searchable docs

`tools/ingest_ref_docs/ingest_ref_docs.py` indexes public documentation trees into
`ref_docs_local/index.sqlite` (git-ignored) and refuses archives that look like confidential SDK
material; `tools/ingest_ref_docs/query.py` searches the index. Sources recorded with provenance
`licensed-confidential` are never read (CLAUDE.md). A good first source is the DirectX-Specs clone:

```bash
.venv/Scripts/python.exe -I tools/ingest_ref_docs/ingest_ref_docs.py --dir third_party/_quarantine/microsoft__DirectX-Specs --name directx-specs --provenance public
.venv/Scripts/python.exe -I tools/ingest_ref_docs/query.py "enhanced barriers" --source directx-specs
```
