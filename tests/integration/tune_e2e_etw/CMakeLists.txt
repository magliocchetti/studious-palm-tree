# a_validation (4): vi_tune sweep of the stand-in renderer with ETW capture, end to end (docs/PHASE1_DESIGN.md
# "a_validation"; config/must_run.json W4, gate OA-4). refrender_noactivate comes from ../capture_oracle (configured
# first: tests/integration adds its directories in sorted order).
if(NOT TARGET vi_tune_exe OR NOT TARGET refrender_noactivate OR NOT TARGET vi_capture OR NOT TARGET vi_procctl)
  return()
endif()

vi_add_test(tune_e2e_etw SOURCES test_tune_e2e_etw.cpp LIBS vi_capture vi_procctl
            LABELS integration privileged gpu RUN_SERIAL TIMEOUT 3600
            DEFINITIONS "VI_AVAL_GAMES_DIR=L\"${PROJECT_SOURCE_DIR}/config/games\""
            INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/../capture_oracle
                     # vi/refrender/renderer.h for kDefaultPostRollFrames only (header-only use, no renderer code linked)
                     $<TARGET_PROPERTY:vi_refrender,INTERFACE_INCLUDE_DIRECTORIES>
            ENVIRONMENT "VI_NATIVE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data")
add_dependencies(tune_e2e_etw vi_tune_exe refrender_noactivate)
