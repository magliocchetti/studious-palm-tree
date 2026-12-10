# vi_recomp: title-agnostic x86-64 binary analysis, compatibility patching and static recompilation
# toolkit (guest = x86-64 Zen 2 code, host = Lunar Lake). See include/vi/recomp/*.h.
if(NOT TARGET Zydis)
  message(WARNING "VI: Zydis target missing -> src/recompiler is disabled")
  return()
endif()

# CPU-state harness (MASM). ASM_MASM is enabled in the ROOT CMakeLists.txt (CMP0220 is OLD under
# cmake_minimum_required 3.28, so the language must be enabled in the directory common to every consumer:
# vi_recomp, src/isa_bridge and the tests). Built as its own OBJECT library so the C++-only options of
# vi_build_flags (/permissive-, /Zc:*, /arch:AVX2, /EHsc ...) never reach ml64.
add_library(vi_recomp_asm OBJECT cpu_state_x64.asm)
set_target_properties(vi_recomp_asm PROPERTIES LINKER_LANGUAGE CXX)
target_compile_options(vi_recomp_asm PRIVATE /nologo /W3)

add_library(vi_recomp STATIC
  image.cpp
  elf.cpp
  pe.cpp
  loader.cpp
  decoder.cpp
  cfg.cpp
  compat.cpp
  host_features.cpp
  exec_buffer.cpp
  sse4a.cpp
  sse4a_veh.cpp
  lifter_c.cpp
  patcher.cpp
  x64_emit.cpp
  $<TARGET_OBJECTS:vi_recomp_asm>)
target_include_directories(vi_recomp PUBLIC include PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vi_recomp PUBLIC vi_core Zydis)
# The default CPUID profile is taken with vi::runtime::cpuid when the runtime is built (patcher.cpp falls back to
# __cpuidex otherwise).
if(TARGET vi_runtime)
  target_link_libraries(vi_recomp PUBLIC vi_runtime)
  target_compile_definitions(vi_recomp PRIVATE VI_RECOMP_HAS_RUNTIME=1)
endif()

# CLI tool. The library already owns the target name `vi_recomp`, so the executable target is
# `vi_recomp_cli` with OUTPUT_NAME vi_recomp (-> bin/vi_recomp.exe).
add_executable(vi_recomp_cli tool/main.cpp)
set_target_properties(vi_recomp_cli PROPERTIES OUTPUT_NAME vi_recomp)
target_link_libraries(vi_recomp_cli PRIVATE vi_recomp)
