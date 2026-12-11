# tools/: native executables that aggregate components. Python tools live alongside (not built).
# Only the guarding conditions live here: each tool's build lines are in its own subdirectory CMakeLists.txt.
if(VI_BUILD_RUNTIME AND VI_BUILD_GPU AND VI_BUILD_GPU_EXT AND TARGET vi::agility_sdk)
  add_subdirectory(hw_probe)
else()
  message(STATUS "VI: hw_probe skipped (needs runtime+gpu+gpu_ext components and the Agility SDK)")
endif()
if(VI_BUILD_TUNE AND VI_BUILD_TUNE_CLI AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/vi_tune/CMakeLists.txt)
  add_subdirectory(vi_tune)
endif()
