# vi_recomp: title-agnostic x86-64 binary analysis, compatibility patching and static recompilation
# toolkit (guest = x86-64 Zen 2 code, host = Lunar Lake). See include/vi/recomp/*.h.
if(NOT TARGET Zydis)
  message(WARNING "VI: Zydis target missing -> src/recompiler is disabled")
  return()
endif()

add_library(vi_recomp STATIC
  image.cpp
  elf.cpp
  pe.cpp
  loader.cpp
  decoder.cpp
  cfg.cpp
  compat.cpp
  host_features.cpp
  mini_json.cpp
  exec_buffer.cpp
  sse4a.cpp
  sse4a_veh.cpp
  lifter_c.cpp)
target_include_directories(vi_recomp PUBLIC include PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(vi_recomp PUBLIC vi_core Zydis)

# CLI tool. The library already owns the target name `vi_recomp`, so the executable target is
# `vi_recomp_cli` with OUTPUT_NAME vi_recomp (-> bin/vi_recomp.exe).
add_executable(vi_recomp_cli tool/main.cpp)
set_target_properties(vi_recomp_cli PROPERTIES OUTPUT_NAME vi_recomp)
target_link_libraries(vi_recomp_cli PRIVATE vi_recomp)
