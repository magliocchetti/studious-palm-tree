# vi_tune command-line tool (Phase 1 wave 3, docs/PHASE1_DESIGN.md "tune_cli").
#   vi_tune_cli  STATIC  every command; tests link it and inject fakes through vi::tune::cli::Context
#   vi_tune_exe  EXE     main.cpp, OUTPUT_NAME vi_tune: capture's stale-session sweep treats a VI-Capture-<pid> session
#                        as live only when <pid> runs a vi_*.exe image (src/capture/sessions.cpp is_capture_image_name)
if(NOT TARGET vi_tune)
  message(WARNING "VI: vi_tune CLI skipped (needs the vi_tune library: VI_BUILD_TUNE=ON and its dependencies)")
  return()
endif()

# Commit for the reports' reproducibility block, read at configure time. HEAD and the branch ref are configure
# dependencies, so a new commit re-runs the configure step and the stamp never goes stale.
set(VI_TUNE_GIT_COMMIT "unknown")
find_program(VI_GIT_EXECUTABLE git)
if(VI_GIT_EXECUTABLE AND IS_DIRECTORY ${PROJECT_SOURCE_DIR}/.git)
  execute_process(COMMAND ${VI_GIT_EXECUTABLE} -C ${PROJECT_SOURCE_DIR} rev-parse HEAD
                  OUTPUT_VARIABLE _vi_head OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _vi_git_rc)
  if(_vi_git_rc EQUAL 0 AND _vi_head MATCHES "^[0-9a-f]+$")
    set(VI_TUNE_GIT_COMMIT ${_vi_head})
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/.git/HEAD)
  file(READ ${PROJECT_SOURCE_DIR}/.git/HEAD _vi_head_ref)
  if(_vi_head_ref MATCHES "^ref: ([^\n]+)")
    foreach(_vi_ref ${PROJECT_SOURCE_DIR}/.git/${CMAKE_MATCH_1} ${PROJECT_SOURCE_DIR}/.git/packed-refs)
      if(EXISTS ${_vi_ref})
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_vi_ref})
      endif()
    endforeach()
  endif()
endif()

add_library(vi_tune_cli STATIC cli.cpp doctor.cpp learn_cmd.cpp recover.cpp sweep_cmd.cpp)
target_include_directories(vi_tune_cli PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# advapi32: QueryAllTracesW (doctor lists ETW sessions; it never controls one). Import library of an OS component.
target_link_libraries(vi_tune_cli PUBLIC vi_tune PRIVATE advapi32)

add_executable(vi_tune_exe main.cpp)
set_target_properties(vi_tune_exe PROPERTIES OUTPUT_NAME vi_tune)
target_link_libraries(vi_tune_exe PRIVATE vi_tune_cli)
target_compile_definitions(vi_tune_exe PRIVATE
  VI_TUNE_SOURCE_DIR="${PROJECT_SOURCE_DIR}" VI_TUNE_GIT_COMMIT="${VI_TUNE_GIT_COMMIT}")
