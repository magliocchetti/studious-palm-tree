# vi_procctl tests. Correctness only (never timing). Every test acts only on processes it spawned itself (helper
# children inside a KILL_ON_JOB_CLOSE job) and on its own process; none changes the system power mode (the set path
# of test_procctl_power_mode_readonly runs only with VI_TEST_ALLOW_POWER_MODE=1).
if(NOT TARGET vi_procctl)
  return()
endif()

# Helper child, built under two names from the same source: vi_procctl_child matches the shaper's "vi_*" exclusion,
# procctl_dummy does not (so it can be shaped in allow-list mode).
foreach(helper vi_procctl_child procctl_dummy)
  add_executable(${helper} procctl_child.cpp)
  target_link_libraries(${helper} PRIVATE vi_procctl user32)  # user32: the "window" command
endforeach()

foreach(t tiers apply_external launch_direct shaper power_mode_readonly journal_recovery pid_reuse_guard
          elevation_policy exit_watcher)
  # VI_NATIVE_DATA_DIR keeps every undo journal / fake power file inside the build tree.
  vi_add_test(test_procctl_${t} SOURCES test_${t}.cpp LIBS vi_procctl LABELS unit procctl TIMEOUT 240
              ENVIRONMENT "VI_NATIVE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data/${t}")
  add_dependencies(test_procctl_${t} vi_procctl_child procctl_dummy)
endforeach()
