# Third-party notices

This project's own code is licensed under the Apache License 2.0 (`LICENSE`, `NOTICE`). The
components below are permissively licensed third-party code or data that is compiled into this
project's binaries or adapted into committed files. Third-party trees themselves live in the
git-ignored `third_party/` directory and are never committed; how each was obtained and audited is
recorded in `security/DEPENDENCY_AUDIT.md`. GPL/copyleft projects are read for ideas only and are
not listed here because none of their code is used.

| Component | Licence | Where it ends up |
|---|---|---|
| PresentMon v2.6.1 (subset + provider) | MIT | `vi_capture`, `refrender`, two adapted source files |
| Zydis v4.1.1 + its Zycore submodule | MIT | the `vi_recomp` library and everything linking it |
| AMD machine-readable GPU ISA specification | MIT | decoder tables generated at build time into `vi_gpu_xlat` |
| isa_spec_manager + bundled tinyxml2 8.0.0 | MIT / zlib | one test only (`test_decoder_oracle`) |

## PresentMon — MIT

- Source: <https://github.com/GameTechDev/PresentMon>, tag v2.6.1, commit
  `95d0312ab564d89f4b98278a3501ba347259f6cb`.
- Use: `src/capture` compiles a hash-locked subset (PresentData, the metrics calculator under
  `IntelPresentMon/CommonUtilities/mc` and a few small headers; list and hashes in
  `config/pm_subset.lock.json`) from `third_party/GameTechDev__PresentMon` at build time.
  `src/capture/pm_adapter/pm_session.cpp` and `src/capture/pm_adapter/strings.cpp` contain code
  adapted from PresentMon's console (`OutputThread.cpp`, `CsvOutput.cpp`, `MainThread.cpp`) and
  carry this notice in their headers. `src/telemetry/igcl.cpp` reimplements (does not copy) the
  ControlLib version-compatibility thresholds from `IgclControlLibCompatibility.cpp` and cites them.
  `src/refrender` compiles `Provider/PresentMonProvider.cpp` unmodified from the same tree (the
  `vi_pm_provider` object library) to emit PresentMon application markers.
- Not MIT: `IntelPresentMon/ControlLib/igcl/igcl_api.h` is under Intel's own licence. `vi_telemetry`
  compiles against it (type definitions only) from the git-ignored tree; it is never committed or
  redistributed. The matching runtime, `ControlLib.dll`, comes with the Intel graphics driver and is
  loaded from System32 after an Authenticode check.

```text
Copyright (C) 2017-2024 Intel Corporation
Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved
```

The first line is the one in PresentMon's `LICENSE.txt`. Individual files of the compiled subset
carry Intel notices dated between 2017 and 2026 (for example
`Copyright (C) 2017-2026 Intel Corporation`), and several `PresentData` files carry the NVIDIA line
with `SPDX-License-Identifier: MIT`.

Licensed under the MIT License (full text below).

## Zydis and Zycore — MIT

- Source: <https://github.com/zyantific/zydis>, tag v4.1.1 (commit
  `a2278f1d254e492f6a6b39f6cb5d1f5d515659dc`) with the Zycore submodule at `0b2432ced088`, fetched by
  `tools/fetch_deps.py` and built from source by `cmake/ViDeps.cmake`.
- Use: linked into the `vi_recomp` static library, and through it into `vi_recomp.exe`,
  `vi_isa_bridge` and their tests.

```text
Zydis:  Copyright (c) 2014-2024 Florian Bernd
        Copyright (c) 2014-2024 Joel Höner
Zycore: Copyright (c) 2018-2024 Florian Bernd
        Copyright (c) 2018-2024 Joel Höner
```

Licensed under the MIT License (full text below).

## AMD machine-readable GPU ISA specification — MIT

- Source: `AMD_GPU_MR_ISA_XML_2026_08_06.zip` from <https://gpuopen.com/machine-readable-isa/>
  (trust-on-first-use sha256 pin in `config/deps.lock.json`; see `security/DEPENDENCY_AUDIT.md` §5.4).
  The zip has no separate licence file: every XML declares `<License>MIT</License>`, the copyright
  line below and the sensitivity "AMD Public Use".
- Use: `tools/gen_rdna2_tables.py` generates decoder tables from `amdgpu_isa_rdna2.xml` at build time
  (`build/<config>/src/gpu_xlat/generated/rdna2_isa_tables.inc`, whose header repeats the copyright
  line and licence); they are compiled into `vi_gpu_xlat` and its tests and are not committed.

```text
Copyright (c) 2026 Advanced Micro Devices, Inc., or its affiliates.
```

Licensed under the MIT License (full text below).

## Test-only components (not part of any tool)

- **isa_spec_manager** — <https://github.com/GPUOpen-Tools/isa_spec_manager>, commit
  `720736542c7177de7e7970dec53d6a4a72cfef52` (MIT, "Copyright (c) 2026 Advanced Micro Devices, Inc.
  All rights reserved."), compiled from `third_party/` into the `vi_isa_oracle` library that only
  `test_decoder_oracle` links, as an independent reference decoder.
- **tinyxml2 8.0.0** (bundled with isa_spec_manager) — zlib licence, original code by Lee Thomason;
  compiled only into the same test oracle. Its licence text is in
  `third_party/GPUOpen-Tools__isa_spec_manager/source/third_party/tinyxml2/tinyxml2.h`.

## MIT License (text)

```text
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom
the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
OR OTHER DEALINGS IN THE SOFTWARE.
```

## Used but not redistributed

- **Vendor SDKs** — official packages under their own licences, fetched and verified by
  `tools/fetch_deps.py` (versions in `config/deps.lock.json`): Microsoft Agility SDK
  (`Microsoft.Direct3D.D3D12`), DirectX Shader Compiler, DirectStorage, WinPixEventRuntime and the
  Windows SDK NuGet packages; Intel XeSS SDK 3.0.2 (XeSS-SR, XeSS-FG and XeLL; Intel Simplified
  Software License). The project compiles against their headers and import libraries; their runtime
  DLLs are copied next to built executables in the build tree only and are never committed.
- **Build and test tools** — MSVC (Visual Studio), CMake, Ninja and pytest (PyPI, in `.venv`), and
  clang-18 / llvm-objdump-18 / llvm-readobj-18 in WSL Ubuntu. The LLVM tools compile the project's
  own OpenCL kernels into the gfx1030 test corpus; their output is committed as test data under
  `tests/gpu_corpus/out/`.
- **Vendor documents** — the PDFs listed in `docs/vendor/README.md` are cited by section and page
  and are not committed.
