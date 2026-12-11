# vi_tune unit tests (label: tune). Fakes only: no test launches a game, touches a real Documents / settings file,
# changes a process or the power mode, or starts ETW. Real files are written only inside the test's own build-tree data
# directory (VI_DATA_DIR). Correctness only: nothing asserts timing.
if(NOT TARGET vi_tune)
  return()
endif()

# Crash helper of test_tune_settings_txn: applies a settings transaction and kills itself with TerminateProcess at a
# given stage, so the test can prove journal recovery.
add_executable(tune_txn_crash_child tune_txn_crash_child.cpp)
target_link_libraries(tune_txn_crash_child PRIVATE vi_tune)

foreach(t xml_editor json_pointer manifest settings_txn orchestrator_golden gates scoring stats planner learn_diff)
  # src/refrender/include: tune_fakes.h takes kDefaultPostRollFrames from vi/refrender/renderer.h (a header-only
  # constant: no refrender code is linked, so the tests also build with VI_BUILD_REFRENDER=OFF).
  vi_add_test(test_tune_${t} SOURCES test_${t}.cpp LIBS vi_tune LABELS unit tune TIMEOUT 300
              INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src/refrender/include
              DEFINITIONS VI_TUNE_SOURCE_DIR="${PROJECT_SOURCE_DIR}" VI_TUNE_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
              ENVIRONMENT "VI_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data/${t}")
endforeach()
add_dependencies(test_tune_settings_txn tune_txn_crash_child)
target_compile_definitions(test_tune_settings_txn PRIVATE VI_TUNE_CRASH_CHILD=L"$<TARGET_FILE:tune_txn_crash_child>")
