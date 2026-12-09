cmake_minimum_required(VERSION 3.28)
project(vi_native VERSION 0.1.0 LANGUAGES C CXX)

# ---------------------------------------------------------------------------------------------
# VI-NATIVE — single-target native runtime for Intel Core Ultra 7 258V + Arc 140V, Windows 11.
# Components are individually switchable so they can be developed/built in isolation.
# ---------------------------------------------------------------------------------------------
option(VI_BUILD_RUNTIME    "Build src/runtime (CPU topology, scheduler, guest memory)" ON)
option(VI_BUILD_GPU        "Build src/gpu (D3D12 backend, UMA allocator, smoke tests)" ON)
option(VI_BUILD_GPU_EXT    "Build src/gpu_ext (XeSS, DirectStorage, NPU/DXCore, frame pacing)" ON)
option(VI_BUILD_RECOMPILER "Build src/recompiler (loaders, decoder, CFG, lifter)" ON)
option(VI_BUILD_TOOLS      "Build tools/ (hw_probe, ...)" ON)
option(VI_BUILD_TESTS      "Build tests" ON)

if(NOT MSVC)
  message(FATAL_ERROR "VI-NATIVE targets MSVC/clang-cl on Windows 11 x64 only.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>")
# Optimization flags owned here (avoids /Ob2-vs-/Ob3 override warnings from CMake defaults).
set(CMAKE_C_FLAGS_RELEASE "/O2 /Ob3 /DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "/O2 /Ob3 /DNDEBUG")
set(CMAKE_C_FLAGS_RELWITHDEBINFO "/O2 /Ob3 /DNDEBUG")
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "/O2 /Ob3 /DNDEBUG")
set(VI_PYTHON ${CMAKE_SOURCE_DIR}/.venv/Scripts/python.exe)

set(VI_THIRD_PARTY ${CMAKE_SOURCE_DIR}/third_party)

# Common compile options: strict warnings, standards conformance, and the target ISA.
# The single target CPU (Lion Cove + Skymont) supports AVX2/FMA/BMI2/AVX-VNNI but NOT AVX-512,
# so /arch:AVX2 is the correct, verified ceiling (see config/hardware_profile.json).
add_library(vi_build_flags INTERFACE)
target_compile_options(vi_build_flags INTERFACE
  /W4 /permissive- /Zc:__cplusplus /Zc:preprocessor /utf-8 /EHsc /arch:AVX2
  $<$<CONFIG:Release,RelWithDebInfo>:/Gw /Gy>)
target_compile_definitions(vi_build_flags INTERFACE
  WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE _WIN32_WINNT=0x0A00)

include(cmake/ViDeps.cmake)

if(VI_BUILD_TESTS)
  enable_testing()
endif()

add_subdirectory(src/core)
if(VI_BUILD_RUNTIME)
  add_subdirectory(src/runtime)
endif()
if(VI_BUILD_GPU)
  add_subdirectory(src/gpu)
endif()
if(VI_BUILD_GPU_EXT)
  add_subdirectory(src/gpu_ext)
endif()
if(VI_BUILD_RECOMPILER)
  add_subdirectory(src/recompiler)
endif()
if(VI_BUILD_TOOLS)
  add_subdirectory(tools)
endif()
if(VI_BUILD_TESTS)
  add_subdirectory(tests)
endif()
