# vi_tune CLI tests (Phase 1 wave 3, docs/PHASE1_DESIGN.md "tune_cli"; W3 must-run). Each test gets its own
# VI_NATIVE_DATA_DIR in the build tree, so no test touches the real per-user data, Documents or a game.
#   in-process, fakes only:       elevation_policy, learn_diff (nothing is launched, no process is opened)
#   the real vi_tune.exe (child): doctor (read-only), plan_dryrun and recover (files in the test data dir only),
#                                 sweep_inproc (the stand-in renderer HEADLESS: no window, the owner's focus is never taken;
#                                 in-process capture, so no ETW session)
# Correctness only: nothing asserts timing.
if(NOT TARGET vi_tune_cli)
  return()
endif()

foreach(t doctor plan_dryrun sweep_inproc recover elevation_policy learn_diff)
  set(_extra)
  if(t STREQUAL "sweep_inproc")
    set(_extra LABELS unit tune gpu RUN_SERIAL TIMEOUT 900)
  else()
    set(_extra LABELS unit tune TIMEOUT 300)
  endif()
  vi_add_test(test_tune_cli_${t} SOURCES test_${t}.cpp LIBS vi_tune_cli ${_extra}
              INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}
              DEFINITIONS VI_TUNE_EXE=L"$<TARGET_FILE:vi_tune_exe>" VI_TUNE_GAMES_DIR="${PROJECT_SOURCE_DIR}/config/games"
              ENVIRONMENT "VI_NATIVE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data/${t}")
  add_dependencies(test_tune_cli_${t} vi_tune_exe)
  if(TARGET refrender)
    add_dependencies(test_tune_cli_${t} refrender)
  endif()
endforeach()
