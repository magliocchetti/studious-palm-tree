# vi_procctl: limited-rights control of other processes for vi_tune (tiers T0-T3, knobs with read-back, journaled
# restore, opt-in power mode guard and background shaper, direct / URI launch, exit watching). Windows 11 x64 only.
if(NOT TARGET vi_runtime)
  message(WARNING "src/procctl needs vi_runtime (VI_BUILD_RUNTIME=ON); vi_procctl is not built")
  return()
endif()

add_library(vi_procctl STATIC
  procctl.cpp
  knobs.cpp
  launch.cpp
  watch.cpp
  power_mode.cpp
  shaper.cpp)
target_include_directories(vi_procctl PUBLIC include)
target_link_libraries(vi_procctl
  PUBLIC vi_core vi_runtime
  # advapi32: OpenProcessToken / GetTokenInformation / EqualSid; powrprof: user power mode + effective mode
  # notifications; user32: foreground window / EnumWindows / PostMessageW; shell32 + ole32: ShellExecuteExW + COM.
  # Import libraries of OS components only.
  PRIVATE advapi32 powrprof user32 shell32 ole32)
