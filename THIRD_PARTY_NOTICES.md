# Third-party notices

This project's own code is original (planned licence: Apache-2.0, see `docs/SCOPE_AND_LEGAL.md`).
The components below are permissively licensed third-party code that is compiled into this
project's binaries or adapted into committed files. Third-party trees themselves live in the
git-ignored `third_party/` directory and are never committed; how each was obtained and audited is
recorded in `security/DEPENDENCY_AUDIT.md`. GPL/copyleft projects are read for ideas only and are
not listed here because none of their code is used.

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
- Not used: `IntelPresentMon/ControlLib/igcl/igcl_api.h` is under Intel's own licence; it is read
  from the git-ignored tree at build time only and never committed or redistributed.

```text
Copyright (C) 2017-2024 Intel Corporation
Copyright (c) 2025 NVIDIA CORPORATION & AFFILIATES. All rights reserved
```

Licensed under the MIT License (full text below).

## Zydis and Zycore — MIT

- Source: <https://github.com/zyantific/zydis>, tag v4.1.1 (with the Zycore submodule), built from
  source by `cmake/ViDeps.cmake` and linked into `vi_recomp`.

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
- Use: `tools/gen_rdna2_tables.py` generates decoder tables from `amdgpu_isa_rdna2.xml` at build time
  (`build/<config>/src/gpu_xlat/generated/rdna2_isa_tables.inc`); they are compiled into
  `vi_gpu_xlat` and its tests and are not committed. The XML is marked "AMD Public Use".

```text
Copyright (c) 2026 Advanced Micro Devices, Inc., or its affiliates.
```

Licensed under the MIT License (full text below).

## Test-only components (not part of any shipped tool)

- **isa_spec_manager** — <https://github.com/GPUOpen-Tools/isa_spec_manager> (MIT,
  "Copyright (c) 2026 Advanced Micro Devices, Inc."), compiled from `third_party/` into the
  `vi_isa_oracle` library that only `test_decoder_oracle` links, as an independent reference decoder.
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

## Data and tools that are used but not redistributed

- **Microsoft Agility SDK, DXC, DirectStorage, WinPixEventRuntime, Windows SDK** and **Intel XeSS SDK**
  — official vendor packages under their own licences, fetched by `tools/fetch_deps.py`; runtime DLLs
  are copied next to built executables in the build tree only, never committed.
