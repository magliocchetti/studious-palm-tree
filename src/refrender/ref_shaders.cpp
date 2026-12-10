#include "ref_shaders.h"

// Generated at build time by DXC (-Fh): each defines `const unsigned char g_<name>[] = {...}` (internal linkage).
#include "digits_ps.h"
#include "particles_clear_cs.h"
#include "particles_cs.h"
#include "scene_ps.h"
#include "scene_vs.h"
#include "tonemap_ps.h"
#include "upscale_native_cs.h"

namespace vi::refrender::detail {

std::span<const uint8_t> ref_shader_bytes(RefShader id) {
  switch (id) {
    case RefShader::SceneVS: return {g_scene_vs, sizeof g_scene_vs};
    case RefShader::ScenePS: return {g_scene_ps, sizeof g_scene_ps};
    case RefShader::ParticlesCS: return {g_particles_cs, sizeof g_particles_cs};
    case RefShader::ParticlesClearCS: return {g_particles_clear_cs, sizeof g_particles_clear_cs};
    case RefShader::UpscaleNativeCS: return {g_upscale_native_cs, sizeof g_upscale_native_cs};
    case RefShader::TonemapPS: return {g_tonemap_ps, sizeof g_tonemap_ps};
    case RefShader::DigitsPS: return {g_digits_ps, sizeof g_digits_ps};
  }
  return {};
}

D3D12_SHADER_BYTECODE ref_shader(RefShader id) {
  const std::span<const uint8_t> b = ref_shader_bytes(id);
  return {b.data(), b.size()};
}

}  // namespace vi::refrender::detail
