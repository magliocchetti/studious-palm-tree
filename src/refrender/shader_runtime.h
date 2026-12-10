#pragma once
// pso_cache=cold support: compiles scene_ps at startup through IDxcCompiler3 from the HLSL embedded in the binary,
// with -D VI_SALT=<salt>. The salt is compared against a root constant in a branch the compiler cannot fold, so
// every salt yields new DXIL (new hash) and the driver's and the OS's shader caches miss, not only the app's
// pipeline library. (ID3D12Device9::ShaderCacheControl would be the direct way, but it needs Developer Mode,
// which is off on this machine.)
//
// dxcompiler.dll (+ dxil.dll, which signs the container) is loaded from the executable's directory with
// LoadLibraryExW at first use and stays loaded; nothing links against dxcompiler.lib.
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace vi::refrender::detail {

struct RuntimeShader {
  std::vector<uint8_t> dxil;
  double compile_ms = 0;
};

// Same DXC flags as cmake/ViShaders.cmake for release builds (-HV 2021 -WX -O3 -Qstrip_debug -Qstrip_reflect).
std::expected<RuntimeShader, std::string> compile_scene_ps(uint32_t salt);

// A salt in [1, 0xFFFFFFFE] from the OS RNG (0 is the build-time value; 0xFFFFFFFF is the root-constant probe).
uint32_t random_salt();

}  // namespace vi::refrender::detail
