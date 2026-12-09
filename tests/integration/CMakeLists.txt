# Cross-component integration tests. Each test lives in its own tests/integration/<dir>/ with its own
# CMakeLists.txt (owned by the component that creates it) and is picked up here without editing this
# file again (frozen after Phase 1 wave 0). Directories are added in sorted order so the CTest numbering
# is stable; a directory without a CMakeLists.txt is ignored.
file(GLOB _vi_integration_children LIST_DIRECTORIES true RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
     ${CMAKE_CURRENT_SOURCE_DIR}/*)
list(SORT _vi_integration_children)
foreach(_vi_child IN LISTS _vi_integration_children)
  if(IS_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/${_vi_child}
     AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_vi_child}/CMakeLists.txt)
    add_subdirectory(${_vi_child})
  endif()
endforeach()
