# vi_gpu_xlat tests (Track B2). Convention (docs/PHASE1_DESIGN.md b2_decoder, owned here; b2_ir / b2_backend add
# tests/unit/gpu_xlat/test_*.cpp files without editing this file): every test_*.cpp becomes a vi_add_test linked to
# vi_gpu_xlat with labels "unit gpu_xlat" and VI_GPU_CORPUS_DIR; names starting with test_gpu_ also get AGILITY,
# RUN_SERIAL and the label gpu. Correctness only: no test asserts timing.
get_property(_vi_have_tables GLOBAL PROPERTY VI_GPU_XLAT_HAVE_ISA_TABLES)
get_property(_vi_isa_xml_dir GLOBAL PROPERTY VI_AMD_ISA_XML_DIR)

# Test-only oracle: AMD's IsaDecoder from the PROMOTED isa_spec_manager tree (never from _quarantine).
add_subdirectory(isa_oracle)

file(GLOB _vi_gpu_xlat_tests CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/test_*.cpp)
foreach(_src ${_vi_gpu_xlat_tests})
  get_filename_component(_name ${_src} NAME_WE)
  set(_defs VI_GPU_CORPUS_DIR="${PROJECT_SOURCE_DIR}/tests/gpu_corpus"
            VI_GPU_XLAT_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
            VI_AMD_ISA_XML_DIR="${_vi_isa_xml_dir}")
  set(_libs vi_gpu_xlat)
  if(_name STREQUAL "test_decoder_oracle")
    if(TARGET vi_isa_oracle)
      list(APPEND _libs vi_isa_oracle)
      list(APPEND _defs VI_HAVE_ISA_ORACLE=1)
    else()
      list(APPEND _defs VI_HAVE_ISA_ORACLE=0)
    endif()
  endif()
  if(_name MATCHES "^test_gpu_")
    vi_add_test(${_name} SOURCES ${_src} LIBS ${_libs} LABELS unit gpu_xlat gpu AGILITY RUN_SERIAL
                INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} DEFINITIONS ${_defs})
  else()
    vi_add_test(${_name} SOURCES ${_src} LIBS ${_libs} LABELS unit gpu_xlat
                INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} DEFINITIONS ${_defs})
  endif()
endforeach()
