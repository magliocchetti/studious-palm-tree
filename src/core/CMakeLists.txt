add_library(vi_core STATIC
  core.cpp
  json.cpp
  json_read.cpp
  frame_stats.cpp
  csv.cpp
  sha256.cpp
  fs.cpp
  undo_journal.cpp
  win.cpp)
target_include_directories(vi_core PUBLIC include)
target_link_libraries(vi_core PUBLIC vi_build_flags
  # bcrypt: CNG SHA-256 (sha256.cpp); shell32 + ole32 + uuid: SHGetKnownFolderPath / CoTaskMemFree /
  # FOLDERID_* GUIDs (fs.cpp). Import libraries of OS components only.
  PRIVATE bcrypt shell32 ole32 uuid)

# Shared test runner (see include/vi/core/test.h)
add_library(vi_test_main STATIC test_main.cpp)
target_link_libraries(vi_test_main PUBLIC vi_core)

# vi_add_test(<name> SOURCES ... [LIBS ...] [LABELS ...]
#             [RUN_SERIAL] [AGILITY] [TIMEOUT <seconds>]
#             [DEFINITIONS ...] [INCLUDES ...] [ENVIRONMENT NAME=VALUE ...])
#   -> builds an exe linked to vi_test_main and registers it with CTest (exit code 77 = skipped).
#   RUN_SERIAL  : never run concurrently with other tests (windows, GPU timing-sensitive work).
#   AGILITY     : the exe creates a D3D12 device: links vi::agility_sdk and deploys the runtime DLLs
#                 (vi_gpu_ext_deploy when src/gpu_ext defined it, which itself calls vi_copy_runtime_dlls;
#                 otherwise vi_copy_runtime_dlls). The test's .cpp must still contain
#                 VI_D3D12_AGILITY_SDK_EXPORTS() exactly once (vi/core/d3d12_agility.h rule).
#   TIMEOUT     : CTest timeout in seconds (default 300).
#   DEFINITIONS : PRIVATE compile definitions; INCLUDES: PRIVATE include directories.
#   ENVIRONMENT : CTest ENVIRONMENT entries (NAME=VALUE) set while the test runs.
function(vi_add_test name)
  cmake_parse_arguments(T "RUN_SERIAL;AGILITY" "TIMEOUT" "SOURCES;LIBS;LABELS;DEFINITIONS;INCLUDES;ENVIRONMENT" ${ARGN})
  if(T_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "vi_add_test(${name}): unexpected arguments: ${T_UNPARSED_ARGUMENTS}")
  endif()
  add_executable(${name} ${T_SOURCES})
  target_link_libraries(${name} PRIVATE vi_test_main ${T_LIBS})
  if(T_DEFINITIONS)
    target_compile_definitions(${name} PRIVATE ${T_DEFINITIONS})
  endif()
  if(T_INCLUDES)
    target_include_directories(${name} PRIVATE ${T_INCLUDES})
  endif()
  if(T_AGILITY)
    if(TARGET vi::agility_sdk)
      target_link_libraries(${name} PRIVATE vi::agility_sdk)
      if(COMMAND vi_gpu_ext_deploy)
        vi_gpu_ext_deploy(${name})
      else()
        vi_copy_runtime_dlls(${name})
      endif()
    else()
      message(WARNING "vi_add_test(${name} AGILITY): vi::agility_sdk not found (run tools/fetch_deps.py)")
    endif()
  endif()
  add_test(NAME ${name} COMMAND ${name})
  set(_timeout 300)
  if(DEFINED T_TIMEOUT)
    set(_timeout ${T_TIMEOUT})
  endif()
  set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT ${_timeout})
  if(T_LABELS)
    set_tests_properties(${name} PROPERTIES LABELS "${T_LABELS}")
  endif()
  if(T_RUN_SERIAL)
    set_tests_properties(${name} PROPERTIES RUN_SERIAL TRUE)
  endif()
  if(T_ENVIRONMENT)
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "${T_ENVIRONMENT}")
  endif()
endfunction()
