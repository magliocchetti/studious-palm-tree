#pragma once
// Shaders of the reference renderer, compiled at build time by vi_compile_hlsl (cmake/ViShaders.cmake, SM 6.6) and
// embedded as signed DXIL. The fullscreen-triangle vertex shader is vi_gpu's (vi::gpu::ShaderId::FullscreenVS).
#include <cstdint>
#include <span>

#include "vi/gpu/d3d12_common.h"

namespace vi::refrender::detail {

enum class RefShader : uint8_t {
  SceneVS,
  ScenePS,
  ParticlesCS,
  ParticlesClearCS,
  UpscaleNativeCS,
  TonemapPS,
  DigitsPS,
};

std::span<const uint8_t> ref_shader_bytes(RefShader id);
D3D12_SHADER_BYTECODE ref_shader(RefShader id);

}  // namespace vi::refrender::detail
