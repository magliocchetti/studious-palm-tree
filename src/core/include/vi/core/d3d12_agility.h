#pragma once
// D3D12 Agility SDK opt-in. Invoke VI_D3D12_AGILITY_SDK_EXPORTS() exactly ONCE, at namespace scope, in the
// translation unit containing main() of every executable that creates a D3D12 device. Never in a library.
// The redistributable D3D12Core.dll / d3d12SDKLayers.dll are copied to <exe dir>/D3D12/ by
// vi_copy_runtime_dlls(<target>) (cmake/ViDeps.cmake). VI_D3D12_SDK_VERSION comes from the vi::agility_sdk
// target (parsed from the pinned SDK's d3d12.h) so it always matches the redistributed runtime.
#ifndef VI_D3D12_SDK_VERSION
#error "VI_D3D12_SDK_VERSION undefined: link the target against vi::agility_sdk"
#endif

#define VI_D3D12_AGILITY_SDK_EXPORTS()                                                       \
  extern "C" {                                                                               \
  __declspec(dllexport) extern const unsigned int D3D12SDKVersion = VI_D3D12_SDK_VERSION;    \
  __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";                      \
  }
