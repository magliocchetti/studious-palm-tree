# vi_gpu — native D3D12 backend core for Xe2 (Intel Arc 140V). Headless: no window/swapchain here.
#
# Hard dependencies: the pinned Agility SDK headers (vi::agility_sdk) and the pinned DXC compiler
# (VI_DXC_EXE). Shaders are compiled at BUILD time into generated headers (embedded DXIL arrays) so the
# runtime never needs dxcompiler.dll just to run the built-in kernels.
if(NOT TARGET vi::agility_sdk OR NOT VI_DXC_EXE)
  message(WARNING "VI: vi_gpu disabled (needs vi::agility_sdk and VI_DXC_EXE; run tools/fetch_deps.py)")
  return()
endif()

# ---- Build-time HLSL -> DXIL (embedded via dxc -Fh) -------------------------------------------------
# name | profile | entry [| source basename, default = name]. SM 6.6 is the floor: the OS runtime on the
# target reports 6.8, and 6.6 gives us everything the built-in kernels need (raw buffers via root
# descriptors, wave ops) with maximum reach.
set(VI_GPU_SHADER_LIST
  "transform_cs|cs_6_6|main"
  "fma_cs|cs_6_6|main"
  "copy_cs|cs_6_6|main"
  "empty_cs|cs_6_6|main"
  "cb_gather_cs|cs_6_6|main"
  "triangle_vs|vs_6_6|main"
  "fullscreen_vs|vs_6_6|main"
  "solid_ps|ps_6_6|main"
  # Same transform kernel at higher shader models: used to verify (by creating + running a PSO) that the
  # HighestShaderModel the runtime reports is real, not just echoed back.
  "transform_cs_sm68|cs_6_8|main|transform_cs"
  "transform_cs_sm69|cs_6_9|main|transform_cs"
  "transform_cs_sm610|cs_6_10|main|transform_cs")

set(VI_GPU_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/shaders)
set(VI_GPU_SHADER_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/vi_gpu_shaders)
# cmake/ViShaders.cmake: the Phase 0 loop, unchanged (generated headers are byte-identical).
vi_compile_hlsl(VI_GPU_SHADER_HEADERS
  GEN_DIR ${VI_GPU_SHADER_GEN_DIR}
  SOURCE_DIR ${VI_GPU_SHADER_DIR}
  SHADERS ${VI_GPU_SHADER_LIST})

add_library(vi_gpu STATIC
  device.cpp
  caps.cpp
  uma_allocator.cpp
  shaders.cpp
  kernels.cpp
  pso_cache.cpp
  microbench.cpp
  probe.cpp
  ${VI_GPU_SHADER_HEADERS})
target_include_directories(vi_gpu PUBLIC include PRIVATE ${VI_GPU_SHADER_GEN_DIR})
# vi::agility_sdk is PUBLIC: consumers include <vi/gpu/*.h> (which include the Agility d3d12.h) and get
# VI_D3D12_SDK_VERSION for VI_D3D12_AGILITY_SDK_EXPORTS() in their executable.
target_link_libraries(vi_gpu PUBLIC vi_core vi::agility_sdk d3d12 dxgi dxguid PRIVATE version)
