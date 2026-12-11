# vi_isa_bridge tests (component: src/isa_bridge). Correctness only; nothing here measures time.
if(NOT TARGET vi_isa_bridge)
  return()
endif()

# ---- guest DLL -------------------------------------------------------------------------------------------------
# Import libraries generated from .def files: vi_hle_test.dll (no DLL exists; HLE registry only) and ntdll.dll's
# __C_specific_handler (absent from the SDK import libraries). lib.exe /def writes an import library + .exp.
set(_implib ${CMAKE_CURRENT_BINARY_DIR}/implib)
file(MAKE_DIRECTORY ${_implib})
set(_guest_libs)
foreach(def vi_hle_test ntdll_seh)
  add_custom_command(
    OUTPUT ${_implib}/${def}.lib
    COMMAND ${CMAKE_AR} /nologo /machine:x64 /def:${CMAKE_CURRENT_SOURCE_DIR}/guest/${def}.def /out:${_implib}/${def}.lib
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/guest/${def}.def
    COMMENT "import library ${def}.lib"
    VERBATIM)
  list(APPEND _guest_libs ${_implib}/${def}.lib)
endforeach()
add_custom_target(bridge_guest_implibs DEPENDS ${_guest_libs})

# Built like an ordinary release DLL without the CRT: /O2 (Release flags), /GS- (no security-cookie calls),
# /NODEFAULTLIB /NOENTRY, fixed preferred base (32 TiB, far from where Windows places images) with DYNAMICBASE kept
# so the image carries base relocations. Deliberately NOT linked to vi_build_flags (guest = baseline x86-64).
add_library(bridge_guest SHARED guest/bridge_guest.c guest/bridge_guest_frames.asm)
add_dependencies(bridge_guest bridge_guest_implibs)
target_compile_options(bridge_guest PRIVATE $<$<COMPILE_LANGUAGE:C>:/W4 /GS-> $<$<COMPILE_LANGUAGE:ASM_MASM>:/nologo /W3>)
target_link_options(bridge_guest PRIVATE /NODEFAULTLIB /NOENTRY /BASE:0x200000000000 /DYNAMICBASE
  /EXPORT:gf_frame_rcp /EXPORT:gf_save_cpuid /EXPORT:gf_frame_extrq /EXPORT:gf_other_handler)
target_link_libraries(bridge_guest PRIVATE kernel32 ${_guest_libs})

set(_guest_def VI_BRIDGE_GUEST_PATH="$<TARGET_FILE:bridge_guest>")
set(_bridge_tests load_preferred load_relocated diff seh unwind_trampolines wx unload)
foreach(t ${_bridge_tests})
  # seh_calls.cpp holds the __try/__except wrappers (no C++ objects with destructors in those functions);
  # INCLUDES src/isa_bridge: white-box checks of the internal handler registry (fault_fixup.h).
  vi_add_test(test_bridge_${t} SOURCES test_bridge_${t}.cpp seh_calls.cpp LIBS vi_isa_bridge
              LABELS unit isa_bridge TIMEOUT 300 DEFINITIONS ${_guest_def}
              INCLUDES ${PROJECT_SOURCE_DIR}/src/isa_bridge)
  add_dependencies(test_bridge_${t} bridge_guest)
endforeach()

# ---- CLI smoke tests ---------------------------------------------------------------------------------------------
set(_cli_out ${CMAKE_CURRENT_BINARY_DIR}/cli_out)
file(MAKE_DIRECTORY ${_cli_out})
add_test(NAME isa_bridge_cli_load
  COMMAND vi_isa_bridge_cli load $<TARGET_FILE:bridge_guest> --report ${_cli_out}/load.json
          --allow kernel32.dll!QueryPerformanceCounter --allow kernel32.dll!RaiseException
          --allow ntdll.dll!__C_specific_handler)
# extrq(0x123456789ABCDEF0, len 12, idx 4) = bits 15:4 = 0xDEF
add_test(NAME isa_bridge_cli_call COMMAND vi_isa_bridge_cli call $<TARGET_FILE:bridge_guest> g_extrq_imm 0x123456789ABCDEF0)
set_tests_properties(isa_bridge_cli_call PROPERTIES PASS_REGULAR_EXPRESSION "g_extrq_imm -> 3567 \\(0xdef\\)")
set_tests_properties(isa_bridge_cli_load isa_bridge_cli_call PROPERTIES LABELS "unit;isa_bridge" TIMEOUT 120)
