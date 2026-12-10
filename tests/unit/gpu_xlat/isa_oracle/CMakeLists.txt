# vi_isa_oracle: AMD's IsaDecoder (GPUOpen-Tools/isa_spec_manager, MIT) as a TEST-ONLY static library, the
# independent oracle of test_decoder_oracle. Built only when BOTH the promoted tree and the AMD ISA XML exist;
# never from third_party/_quarantine. Upstream builds it as C++17 (its CMakeLists.txt:11) from the source list of
# source/isa_decoder/CMakeLists.txt, with its bundled tinyxml2 8.0.0 (tinyxml2.h:106-107). That tinyxml2's
# CVE-2024-50614/50615 asserts are live only in Debug builds; here it parses only the pinned AMD XML.
# Not linked to vi_build_flags (third-party code): /W3 as specified, warnings of this third-party code are not
# part of the project's /W4 zero-warning rule and are suppressed (/W0) only if upstream needs it.
set(_ism ${VI_THIRD_PARTY}/GPUOpen-Tools__isa_spec_manager)
get_property(_vi_have_tables GLOBAL PROPERTY VI_GPU_XLAT_HAVE_ISA_TABLES)
if(NOT EXISTS ${_ism}/include/amdisa/isa_decoder.h OR NOT _vi_have_tables)
  message(STATUS "VI: isa_spec_manager oracle not built (needs the promoted third_party/GPUOpen-Tools__isa_spec_manager "
                 "and the AMD ISA XML); test_decoder_oracle will exit 77")
  return()
endif()

add_library(vi_isa_oracle STATIC EXCLUDE_FROM_ALL
  ${_ism}/source/isa_decoder/isa_decoder.cpp
  ${_ism}/source/isa_decoder/v1_1_1/isa_decoder_v1_1_1.cpp
  ${_ism}/source/common/amdisa_utility.cpp
  ${_ism}/source/common/amdisa_structures.cpp
  ${_ism}/source/common/isa_xml_reader.cpp
  ${_ism}/source/common/xml_expression_tree_reader.cpp
  ${_ism}/source/third_party/tinyxml2/tinyxml2.cpp)
target_include_directories(vi_isa_oracle
  PRIVATE ${_ism}/source/common ${_ism}/source/third_party/tinyxml2 ${_ism}/source/isa_decoder
  )
target_include_directories(vi_isa_oracle SYSTEM PUBLIC ${_ism}/include)
set_target_properties(vi_isa_oracle PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_compile_options(vi_isa_oracle PRIVATE /W3 /EHsc /utf-8)
target_compile_definitions(vi_isa_oracle PRIVATE _CRT_SECURE_NO_WARNINGS)
