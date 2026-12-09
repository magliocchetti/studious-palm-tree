#pragma once
// Built-in shaders, compiled at build time by DXC (src/gpu/CMakeLists.txt) and embedded as DXIL.
#include <cstdint>
#include <span>

#include "vi/gpu/d3d12_common.h"

namespace vi::gpu {

enum class ShaderId : uint32_t {
  TransformCS,   // fill/transform: dst[i] = (mode ? src[i] : i) * mul + add
  FmaCS,         // FP32 FMA throughput (128 FMA per loop trip per thread)
  CopyCS,        // 16-byte grid-stride buffer copy
  EmptyCS,       // empty kernel (dispatch overhead)
  CbGatherCS,    // root CBV (b1) -> 16 uint32 into dst
  TriangleVS,    // fixed triangle covering the RT centre, not the corners
  FullscreenVS,  // oversized fullscreen triangle
  SolidPS,       // colour from root constants
  // TransformCS compiled for cs_6_8 / cs_6_9 / cs_6_10: shader-model verification only.
  TransformCS_SM68,
  TransformCS_SM69,
  TransformCS_SM610,
  Count
};

std::span<const uint8_t> shader_bytes(ShaderId id);
D3D12_SHADER_BYTECODE shader_bytecode(ShaderId id);
const char* shader_name(ShaderId id);
const char* shader_profile(ShaderId id);

}  // namespace vi::gpu
