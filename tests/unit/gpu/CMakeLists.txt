# vi_gpu unit tests (CTest label: gpu). Every executable opts into the Agility SDK
# (VI_D3D12_AGILITY_SDK_EXPORTS in its .cpp) and gets D3D12Core.dll/d3d12SDKLayers.dll copied to
# <exe dir>/D3D12/ by vi_copy_runtime_dlls. Set VI_D3D12_DEBUG=1 (or VI_D3D12_GBV=1) to run them under
# the debug layer; every GPU test asserts zero debug-layer errors.
if(NOT TARGET vi_gpu)
  return()
endif()

foreach(t device uma triangle pso_cache microbench)
  vi_add_test(test_gpu_${t} SOURCES test_gpu_${t}.cpp LIBS vi_gpu LABELS gpu)
  target_include_directories(test_gpu_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  vi_copy_runtime_dlls(test_gpu_${t})
endforeach()
