# tools/: native executables that aggregate components. Python tools live alongside (not built).
if(VI_BUILD_RUNTIME AND VI_BUILD_GPU AND VI_BUILD_GPU_EXT AND TARGET vi::agility_sdk)
  add_executable(hw_probe hw_probe/main.cpp)
  target_link_libraries(hw_probe PRIVATE vi_runtime vi_gpu vi_gpu_ext vi::agility_sdk)
  vi_gpu_ext_deploy(hw_probe)   # = vi_copy_runtime_dlls + XeSS DLLs the shared glob misses
else()
  message(STATUS "VI: hw_probe skipped (needs runtime+gpu+gpu_ext components and the Agility SDK)")
endif()
