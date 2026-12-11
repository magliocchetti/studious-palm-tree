# vi_capture: per-frame present timing from ETW through a pinned, hash-verified subset of Intel's PresentMon
# (MIT) compiled from third_party/GameTechDev__PresentMon (docs/PHASE1_DESIGN.md "capture").
#   vi_pm_presentdata, vi_pm_metrics   vendored code, compiled from <build>/pm_subset
#                                      (src/capture/cmake/ViPresentData.cmake)
#   vi_capture_pm_adapter (OBJECT)     our code that includes PresentData / mc headers (pm_adapter/*.cpp)
#   vi_capture (STATIC)                public API (include/vi/capture), vi_build_flags, no PresentMon types
#   vi_capture (executable)            the CLI, tool/main.cpp (output name vi_capture.exe)
if(NOT TARGET vi_runtime)
  message(WARNING "vi_capture needs src/runtime (VI_BUILD_RUNTIME=ON); component skipped")
  return()
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ViPresentData.cmake)

add_library(vi_capture STATIC
  capture.cpp
  frames.cpp
  privilege.cpp
  process_names.cpp
  sessions.cpp
  summary.cpp)
target_include_directories(vi_capture PUBLIC include PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# advapi32: token queries, QueryAllTracesW / ControlTraceW. Import libraries of OS components only.
# vi_build_flags also arrives through vi_core (PUBLIC); it is listed here as well to keep the flags explicit.
target_link_libraries(vi_capture PUBLIC vi_core PRIVATE vi_build_flags vi_runtime advapi32)

if(VI_CAPTURE_HAVE_PM)
  # Our adapter TUs: /W4 like the rest of the project, but with the vendored defines (no vi_build_flags) and the
  # staged tree as an EXTERNAL include root, so PresentMon's own headers are compiled with warnings off
  # (CMake emits /external:I + /external:W0 for SYSTEM include directories with MSVC).
  add_library(vi_capture_pm_adapter OBJECT
    pm_adapter/pm_session.cpp
    pm_adapter/strings.cpp)
  vi_pm_apply_vendored_settings(vi_capture_pm_adapter)
  target_compile_options(vi_capture_pm_adapter PRIVATE /W4 /permissive- /EHsc /utf-8 /Zc:__cplusplus)
  target_include_directories(vi_capture_pm_adapter SYSTEM PRIVATE "${VI_PM_SUBSET}")
  target_include_directories(vi_capture_pm_adapter PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/pm_adapter)

  target_sources(vi_capture PRIVATE $<TARGET_OBJECTS:vi_capture_pm_adapter>)
  # capture.cpp includes the log shim (the same header the vendored code uses) to install its sink.
  target_include_directories(vi_capture SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/pm_shim)
  target_compile_definitions(vi_capture PRIVATE VI_CAPTURE_HAVE_PM=1 VI_CAPTURE_PM_COMMIT="${VI_PM_COMMIT}")
  target_link_libraries(vi_capture PRIVATE vi_pm_presentdata vi_pm_metrics)
else()
  target_compile_definitions(vi_capture PRIVATE VI_CAPTURE_HAVE_PM=0)
endif()

# CLI. The target is vi_capture_cli (vi_capture is the library); the file is vi_capture.exe.
add_executable(vi_capture_cli tool/main.cpp)
# ARCHIVE_OUTPUT_NAME: the MSVC link rule always passes /implib for executables; without a distinct name it
# would be lib/vi_capture.lib, the static library's own file.
set_target_properties(vi_capture_cli PROPERTIES OUTPUT_NAME vi_capture ARCHIVE_OUTPUT_NAME vi_capture_cli)
target_link_libraries(vi_capture_cli PRIVATE vi_capture)

# For tests/unit/capture (directory scope variables do not propagate upward; cache them for the test dir).
set(VI_CAPTURE_HAVE_PM ${VI_CAPTURE_HAVE_PM} CACHE INTERNAL "vi_capture was built with the PresentMon subset")
set(VI_CAPTURE_PM_ROOT "${VI_PM_ROOT}" CACHE INTERNAL "PresentMon source root used by vi_capture")
set(VI_CAPTURE_SHIM_DIR "${CMAKE_CURRENT_SOURCE_DIR}/pm_shim" CACHE INTERNAL "vi_capture PresentMon shim directory")
