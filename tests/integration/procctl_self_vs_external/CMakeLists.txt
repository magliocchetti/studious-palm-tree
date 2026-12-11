# a_validation (3): the renderer's self-applied process policy vs the same policy applied by procctl
# (docs/PHASE1_DESIGN.md "a_validation"; config/must_run.json W4). No privilege; headless (no window).
if(NOT TARGET vi_procctl OR NOT TARGET refrender)
  return()
endif()

vi_add_test(procctl_self_vs_external SOURCES test_procctl_self_vs_external.cpp LIBS vi_procctl
            LABELS integration gpu RUN_SERIAL TIMEOUT 3600
            INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/../capture_oracle
            ENVIRONMENT "VI_NATIVE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data")
add_dependencies(procctl_self_vs_external refrender)
