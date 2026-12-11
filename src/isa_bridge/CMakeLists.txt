# vi_isa_bridge (B1): loads PE32+ x64 guest DLLs and runs them natively with vi_recomp's compatibility patches.
# See include/vi/isa_bridge/guest_module.h.
if(NOT TARGET vi_recomp OR NOT TARGET vi_runtime)
  message(WARNING "VI: src/isa_bridge needs vi_recomp and vi_runtime -> disabled")
  return()
endif()

add_library(vi_isa_bridge STATIC
  guest_module.cpp
  eh_guard.cpp
  unwind.cpp
  fault_fixup.cpp)
target_include_directories(vi_isa_bridge PUBLIC include PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# ntdll: RtlAddGrowableFunctionTable / RtlDeleteGrowableFunctionTable (the SDK's kernel32.lib does not list them).
target_link_libraries(vi_isa_bridge PUBLIC vi_recomp vi_runtime vi_core PRIVATE ntdll)

# CLI. OUTPUT_NAME vi_isa_bridge -> bin/vi_isa_bridge.exe (the library owns the target name).
add_executable(vi_isa_bridge_cli tool/main.cpp)
set_target_properties(vi_isa_bridge_cli PROPERTIES OUTPUT_NAME vi_isa_bridge)
target_link_libraries(vi_isa_bridge_cli PRIVATE vi_isa_bridge)
