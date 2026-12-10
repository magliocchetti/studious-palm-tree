// CSV string columns of the PresentMon console, re-implemented with identical output strings.
//
// Adapted from PresentMon v2.6.1, PresentMon/CsvOutput.cpp (PresentModeToString, RuntimeToString,
// FrameTypeToString; https://github.com/GameTechDev/PresentMon, tag v2.6.1, commit 95d0312a). Those functions
// live in the console application, outside the PresentData subset vi_capture compiles, so the mapping is
// reproduced here. FrameTypeToString's DEBUG_FRAME_TYPE variant is not reproduced (it is off upstream).
//
// Original work: Copyright (C) 2017-2024 Intel Corporation; Copyright (c) 2025 NVIDIA CORPORATION &
// AFFILIATES. All rights reserved. Licensed under the MIT License:
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"),
//   to deal in the Software without restriction, including without limitation
//   the rights to use, copy, modify, merge, publish, distribute, sublicense,
//   and/or sell copies of the Software, and to permit persons to whom
//   the Software is furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included
//   in all copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
//   OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
//   THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
//   OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
//   ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
//   OR OTHER DEALINGS IN THE SOFTWARE.
#include "strings.h"

namespace vi::capture::detail {

const char* present_mode_text(PresentMode mode) {
  switch (mode) {
    case PresentMode::Hardware_Legacy_Flip: return "Hardware: Legacy Flip";
    case PresentMode::Hardware_Legacy_Copy_To_Front_Buffer: return "Hardware: Legacy Copy to front buffer";
    case PresentMode::Hardware_Independent_Flip: return "Hardware: Independent Flip";
    case PresentMode::Composed_Flip: return "Composed: Flip";
    case PresentMode::Composed_Copy_GPU_GDI: return "Composed: Copy with GPU GDI";
    case PresentMode::Composed_Copy_CPU_GDI: return "Composed: Copy with CPU GDI";
    case PresentMode::Hardware_Composed_Independent_Flip: return "Hardware Composed: Independent Flip";
    default: return "Other";
  }
}

const char* runtime_text(Runtime runtime) {
  switch (runtime) {
    case Runtime::DXGI: return "DXGI";
    case Runtime::D3D9: return "D3D9";
    default: return "Other";
  }
}

const char* frame_type_text(FrameType type) {
  switch (type) {
    // NotSet and Repeated print as "Application" in release builds of the console.
    case FrameType::NotSet:
    case FrameType::Repeated:
    case FrameType::Application: return "Application";
    case FrameType::Intel_XEFG: return "Intel XeSS-FG";
    case FrameType::AMD_AFMF: return "AMD AFMF";
    default: return "Unknown";
  }
}

}  // namespace vi::capture::detail
