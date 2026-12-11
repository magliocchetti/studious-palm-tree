# a_validation (1) and (2): live ETW capture vs the stand-in renderer's in-process ground truth (docs/PHASE1_DESIGN.md
# "a_validation"; config/must_run.json W4, gate OA-4). Correctness only, never timing.
#   refrender_noactivate  EXE  refrender.exe whose windowed runs never activate their window (also used by tune_e2e_etw)
#   test_capture_oracle   EXE  both cases; named test_capture_*.exe so capture's stale-session sweep treats its
#                              VI-Capture-<pid> session as live (vi::capture::is_capture_image_name)
if(NOT TARGET vi_capture OR NOT TARGET vi_procctl OR NOT TARGET vi_refrender OR NOT TARGET vi_refrender_features
   OR NOT COMMAND vi_gpu_ext_deploy)
  return()
endif()

add_executable(refrender_noactivate refrender_noactivate.cpp)
target_link_libraries(refrender_noactivate PRIVATE vi_refrender vi_refrender_features)
vi_gpu_ext_deploy(refrender_noactivate)  # Agility D3D12Core (.\D3D12\), DXC, XeSS, DirectStorage, as for refrender.exe

add_executable(test_capture_oracle test_capture_oracle.cpp)
target_link_libraries(test_capture_oracle PRIVATE vi_test_main vi_capture vi_procctl)
# vi/refrender/settings.h for the exit-code constants only (header-only use: no renderer code is linked).
target_include_directories(test_capture_oracle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                           $<TARGET_PROPERTY:vi_refrender,INTERFACE_INCLUDE_DIRECTORIES>)
add_dependencies(test_capture_oracle refrender_noactivate)

foreach(_vi_case "capture_oracle|oracle_app_frames" "capture_oracle_fg|oracle_frame_gen")
  string(REPLACE "|" ";" _vi_case "${_vi_case}")
  list(GET _vi_case 0 _vi_name)
  list(GET _vi_case 1 _vi_filter)
  add_test(NAME ${_vi_name} COMMAND test_capture_oracle ${_vi_filter})
  set_tests_properties(${_vi_name} PROPERTIES
    SKIP_RETURN_CODE 77 TIMEOUT 3600 RUN_SERIAL TRUE LABELS "integration;privileged;gpu"
    ENVIRONMENT "VI_NATIVE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data")
endforeach()
