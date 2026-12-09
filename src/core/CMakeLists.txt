add_library(vi_core STATIC core.cpp json.cpp)
target_include_directories(vi_core PUBLIC include)
target_link_libraries(vi_core PUBLIC vi_build_flags)

# Shared test runner (see include/vi/core/test.h)
add_library(vi_test_main STATIC test_main.cpp)
target_link_libraries(vi_test_main PUBLIC vi_core)

# vi_add_test(<name> SOURCES ... LIBS ...) -> builds an exe and registers it with CTest.
function(vi_add_test name)
  cmake_parse_arguments(T "" "" "SOURCES;LIBS;LABELS" ${ARGN})
  add_executable(${name} ${T_SOURCES})
  target_link_libraries(${name} PRIVATE vi_test_main ${T_LIBS})
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)
  if(T_LABELS)
    set_tests_properties(${name} PROPERTIES LABELS "${T_LABELS}")
  endif()
endfunction()
