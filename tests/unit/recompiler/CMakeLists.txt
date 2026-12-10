# vi_recomp unit tests (component: src/recompiler).

# ---- guest DLL ---------------------------------------------------------------------------------
# Synthetic integer-only guest functions built like an ordinary release DLL (cl /O2 from the Release
# flags). Deliberately NOT linked to vi_build_flags: the guest models baseline x86-64 code, so no
# /arch:AVX2. /GS- keeps security-cookie calls out of the guest functions.
add_library(guest_dll SHARED guest/guest.c)
target_compile_options(guest_dll PRIVATE /W4 /GS-)

set(VI_GUEST_FUNCTIONS
  guest_gcd guest_fib_iter guest_popcount_loop guest_collatz_steps guest_dense_switch guest_checksum
  guest_factorial guest_bubble_sort guest_gcd3 guest_mix6 guest_float_mix)
list(JOIN VI_GUEST_FUNCTIONS "," _guest_fn_csv)

# ---- unit tests --------------------------------------------------------------------------------
vi_add_test(test_recomp_elf SOURCES test_elf.cpp LIBS vi_recomp LABELS unit recompiler)
vi_add_test(test_recomp_decoder SOURCES test_decoder.cpp LIBS vi_recomp LABELS unit recompiler)
vi_add_test(test_recomp_compat SOURCES test_compat.cpp LIBS vi_recomp LABELS unit recompiler)
vi_add_test(test_recomp_sse4a SOURCES test_sse4a.cpp LIBS vi_recomp LABELS unit recompiler)
vi_add_test(test_recomp_lifter_rt SOURCES test_lifter_rt.cpp LIBS vi_recomp LABELS unit recompiler)
vi_add_test(test_recomp_lifter SOURCES test_lifter.cpp LIBS vi_recomp LABELS unit recompiler)

# ---- compatibility patcher (vi/recomp/patcher.h) + CPU-state harness (cpu_state_x64.asm) ----------------
# Correctness only. The harness is single-threaded by design (process-wide globals), so each test exe runs its
# cases sequentially; RUN_SERIAL is not needed because every exe has its own process.
vi_add_test(test_recomp_patch_equiv SOURCES test_patch_equiv.cpp LIBS vi_recomp LABELS unit recompiler TIMEOUT 300)
vi_add_test(test_recomp_patch_invariants SOURCES test_patch_invariants.cpp LIBS vi_recomp LABELS unit recompiler
            TIMEOUT 300)
# seh_helper.cpp holds the __try/__except wrappers (no C++ objects with destructors in those functions).
vi_add_test(test_recomp_patch_unmasked SOURCES test_patch_unmasked.cpp seh_helper.cpp LIBS vi_recomp
            LABELS unit recompiler TIMEOUT 300)
# INCLUDES src/recompiler: white-box round trip of the internal relocation encoder (x64_emit.h).
vi_add_test(test_recomp_patch_spans SOURCES test_patch_spans.cpp seh_helper.cpp LIBS vi_recomp LABELS unit recompiler
            TIMEOUT 300 DEFINITIONS VI_GUEST_DLL_PATH="$<TARGET_FILE:guest_dll>"
            INCLUDES ${PROJECT_SOURCE_DIR}/src/recompiler)
add_dependencies(test_recomp_patch_spans guest_dll)

foreach(t test_recomp_pe test_recomp_cfg)
  string(REPLACE "test_recomp_" "" _src ${t})
  vi_add_test(${t} SOURCES test_${_src}.cpp LIBS vi_recomp LABELS unit recompiler)
  target_compile_definitions(${t} PRIVATE VI_GUEST_DLL_PATH="$<TARGET_FILE:guest_dll>")
  add_dependencies(${t} guest_dll)
endforeach()

# ---- build-time static recompilation of guest_dll + differential test ------------------------
set(_lifted ${CMAKE_CURRENT_BINARY_DIR}/lifted_guest.cpp)
set(_report ${CMAKE_CURRENT_BINARY_DIR}/lifted_guest_report.json)
add_custom_command(
  OUTPUT ${_lifted} ${_report}
  COMMAND vi_recomp_cli lift $<TARGET_FILE:guest_dll> --functions ${_guest_fn_csv} --out ${_lifted} --report ${_report}
  DEPENDS vi_recomp_cli guest_dll
  COMMENT "vi_recomp lift guest_dll -> lifted_guest.cpp"
  VERBATIM)
vi_add_test(test_recomp_lift_diff SOURCES test_lift_diff.cpp ${_lifted} LIBS vi_recomp LABELS unit recompiler)
target_compile_definitions(test_recomp_lift_diff PRIVATE
  VI_GUEST_DLL_PATH="$<TARGET_FILE:guest_dll>" VI_LIFT_REPORT_PATH="${_report}")
add_dependencies(test_recomp_lift_diff guest_dll)

# ---- CLI smoke tests (exit code 0 + JSON written) ---------------------------------------------
set(_cli_out ${CMAKE_CURRENT_BINARY_DIR}/cli_out)
file(MAKE_DIRECTORY ${_cli_out})
add_test(NAME recomp_cli_info COMMAND vi_recomp_cli info $<TARGET_FILE:guest_dll> --out ${_cli_out}/info.json)
add_test(NAME recomp_cli_disasm
  COMMAND vi_recomp_cli disasm $<TARGET_FILE:guest_dll> --start guest_dense_switch --count 24 --out ${_cli_out}/disasm.txt)
add_test(NAME recomp_cli_cfg COMMAND vi_recomp_cli cfg $<TARGET_FILE:guest_dll> --insns --out ${_cli_out}/cfg.json)
add_test(NAME recomp_cli_scan COMMAND vi_recomp_cli scan $<TARGET_FILE:guest_dll> --out ${_cli_out}/scan.json)
file(WRITE ${_cli_out}/host_features.json "{\"features\": [\"sse2\", \"sse4.1\", \"avx2\", \"fma\"]}\n")
add_test(NAME recomp_cli_scan_host_file
  COMMAND vi_recomp_cli scan $<TARGET_FILE:guest_dll> --linear --host-features ${_cli_out}/host_features.json
          --out ${_cli_out}/scan_linear.json)
add_test(NAME recomp_cli_bad_input COMMAND vi_recomp_cli info ${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt)
add_test(NAME recomp_cli_bad_usage COMMAND vi_recomp_cli lift $<TARGET_FILE:guest_dll> --functions no_such_fn
          --out ${_cli_out}/never.cpp)
# Negative tests must hit the intended diagnostic: WILL_FAIL alone would also pass on a crash (any non-zero
# exit code). The regex requires the specific error path (exit code is then not checked by CTest; the
# diagnostic is only printed on the `return 1` paths of main.cpp).
set_tests_properties(recomp_cli_bad_input PROPERTIES
  PASS_REGULAR_EXPRESSION "ERROR .*unrecognized image format \\(neither ELF nor PE\\)")
set_tests_properties(recomp_cli_bad_usage PROPERTIES PASS_REGULAR_EXPRESSION "ERROR +lift: unknown function 'no_such_fn'")
set_tests_properties(recomp_cli_info recomp_cli_disasm recomp_cli_cfg recomp_cli_scan recomp_cli_scan_host_file
  recomp_cli_bad_input recomp_cli_bad_usage PROPERTIES LABELS "unit;recompiler" TIMEOUT 120)

# patch-plan on guest_dll: exits 0 (which includes a successful dry-run emission of every planned trampoline) and
# its JSON parses with vi::json::parse (checked by an independent reader, recomp_json_check); the same with a
# --policy file (red-zone guest + explicit CPUID profile), and an invalid policy is rejected with its diagnostic
# (run_patch_plan.cmake).
add_executable(recomp_json_check json_check.cpp)
target_link_libraries(recomp_json_check PRIVATE vi_core)
add_test(NAME recomp_cli_patch_plan
  COMMAND ${CMAKE_COMMAND} -DCLI=$<TARGET_FILE:vi_recomp_cli> -DCHECK=$<TARGET_FILE:recomp_json_check>
          -DIMAGE=$<TARGET_FILE:guest_dll> -DOUT=${_cli_out}/patch_plan.json -DHOST=${_cli_out}/host_features.json
          -P ${CMAKE_CURRENT_SOURCE_DIR}/run_patch_plan.cmake)
set_tests_properties(recomp_cli_patch_plan PROPERTIES LABELS "unit;recompiler" TIMEOUT 120)
