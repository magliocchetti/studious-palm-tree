# refrender tests (labels gpu, refrender). Every test_*.cpp here becomes one executable, including the wave-3
# test_feat_*.cpp files of refrender_features, so later components add tests without editing this file.
# Each test gets its own VI_NATIVE_DATA_DIR inside the build tree (settings file, PSO cache) so no test touches the
# real per-user data directory. Window tests ('window' in the name) and feature tests ('feat') run serially.
if(NOT TARGET vi_refrender OR NOT TARGET vi_refrender_features OR NOT TARGET refrender)
  return()
endif()

file(GLOB VI_REFRENDER_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp)
foreach(_src IN LISTS VI_REFRENDER_TEST_SOURCES)
  get_filename_component(_name ${_src} NAME_WE)
  set(_serial "")
  if(_name MATCHES "window|feat")
    set(_serial RUN_SERIAL)
  endif()
  set(_env "VI_NATIVE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data/${_name}")
  if(_name STREQUAL "test_refrender_gbv")
    # D3D12 debug layer + GPU-based validation. Unavailable until Graphics Tools is installed (OA-5): then the test
    # exits 77 instead of passing vacuously.
    list(APPEND _env "VI_D3D12_DEBUG=1" "VI_D3D12_GBV=1")
  endif()
  vi_add_test(${_name} SOURCES ${_src}
              LIBS vi_refrender vi_refrender_features
              LABELS gpu refrender
              AGILITY ${_serial}
              TIMEOUT 300
              INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}
              ENVIRONMENT ${_env})
  # CLI contract tests run refrender.exe from the same output directory.
  add_dependencies(${_name} refrender)
endforeach()
