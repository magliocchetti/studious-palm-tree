# vi_gpu_xlat - Track B2: RDNA2 decoder + code-object reader (b2_decoder, wave 2); IR / interpreter (b2_ir,
# wave 3) and DXIL backend (b2_backend, wave 4) extend it through the conventions below without editing this file
# (docs/PHASE1_DESIGN.md, b2_decoder "CMAKE CONVENTIONS"):
#   * vi_gpu_xlat is a STATIC library of every src/gpu_xlat/<dir>/*.cpp except tool/;
#   * tool/CMakeLists.txt, when it exists, is added as a subdirectory;
#   * links vi_core and vi_runtime, plus vi_gpu and vi::dxc when those targets exist
#     (VI_GPU_XLAT_HAVE_GPU / VI_GPU_XLAT_HAVE_DXC = 1/0);
#   * vi_recomp's ELF layouts (src/recompiler/include/vi/recomp/elf_types.h) are read, never edited or linked.
file(GLOB VI_GPU_XLAT_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*/*.cpp)
list(FILTER VI_GPU_XLAT_SOURCES EXCLUDE REGEX "/tool/[^/]*$")

# ---- RDNA2 ISA tables, generated at BUILD time from AMD's ISA XML (OA-3; MIT, "AMD Public Use").
# tools/gen_rdna2_tables.py finds the file by <ArchitectureName>, refuses DOCTYPE/ENTITY, checks the sha256 pinned
# in config/deps.lock.json and writes rdna2_isa_tables.inc into the build tree (never committed: licence gate).
set(VI_AMD_ISA_XML_DIR ${VI_THIRD_PARTY}/amd_isa_xml)
file(GLOB _vi_isa_xmls ${VI_AMD_ISA_XML_DIR}/*.xml)
set(VI_GPU_XLAT_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
# "XML absent" means no file declares the RDNA2 architecture (the generator's own search, first 64 KiB): other
# architectures' XMLs alone must give VI_GPU_XLAT_HAVE_ISA_TABLES=0, not a generator failure (exit 3) at build time.
set(_vi_have_rdna2_xml FALSE)
foreach(_xml ${_vi_isa_xmls})
  file(READ ${_xml} _head LIMIT 65536)
  if(_head MATCHES "<Architecture>[ \t\r\n]*<ArchitectureName>[ \t\r\n]*AMD RDNA 2[ \t\r\n]*</ArchitectureName>")
    set(_vi_have_rdna2_xml TRUE)
  endif()
endforeach()
unset(_head)
if(_vi_have_rdna2_xml AND EXISTS "${VI_PYTHON}")
  set(_vi_have_tables 1)
  set(_vi_tables_inc ${VI_GPU_XLAT_GEN_DIR}/rdna2_isa_tables.inc)
  add_custom_command(
    OUTPUT ${_vi_tables_inc}
    COMMAND ${VI_PYTHON} -I ${PROJECT_SOURCE_DIR}/tools/gen_rdna2_tables.py
            --xml-dir ${VI_AMD_ISA_XML_DIR}
            --lock ${PROJECT_SOURCE_DIR}/config/deps.lock.json
            --isa-header ${CMAKE_CURRENT_SOURCE_DIR}/include/vi/gpu_xlat/isa.h
            --out ${_vi_tables_inc}
    DEPENDS ${PROJECT_SOURCE_DIR}/tools/gen_rdna2_tables.py ${PROJECT_SOURCE_DIR}/config/deps.lock.json
            ${CMAKE_CURRENT_SOURCE_DIR}/include/vi/gpu_xlat/isa.h ${_vi_isa_xmls}
    COMMENT "gen_rdna2_tables: RDNA2 decoder tables from the AMD ISA XML"
    VERBATIM)
  list(APPEND VI_GPU_XLAT_SOURCES ${_vi_tables_inc})
else()
  set(_vi_have_tables 0)
  message(STATUS "VI: no AMD RDNA 2 ISA XML (or no VI_PYTHON) -> vi_gpu_xlat has no ISA tables (run tools/fetch_deps.py)")
endif()
# Visible to tests/unit/gpu_xlat (the ISA oracle is built only when the XML exists).
set_property(GLOBAL PROPERTY VI_GPU_XLAT_HAVE_ISA_TABLES ${_vi_have_tables})
set_property(GLOBAL PROPERTY VI_AMD_ISA_XML_DIR ${VI_AMD_ISA_XML_DIR})

add_library(vi_gpu_xlat STATIC ${VI_GPU_XLAT_SOURCES})
target_include_directories(vi_gpu_xlat
  PUBLIC include
  PRIVATE ${VI_GPU_XLAT_GEN_DIR} ${PROJECT_SOURCE_DIR}/src/recompiler/include)
target_compile_definitions(vi_gpu_xlat PUBLIC VI_GPU_XLAT_HAVE_ISA_TABLES=${_vi_have_tables})
target_link_libraries(vi_gpu_xlat PUBLIC vi_core)
if(TARGET vi_runtime)
  target_link_libraries(vi_gpu_xlat PUBLIC vi_runtime)
endif()
if(TARGET vi_gpu)
  target_link_libraries(vi_gpu_xlat PUBLIC vi_gpu)
  target_compile_definitions(vi_gpu_xlat PUBLIC VI_GPU_XLAT_HAVE_GPU=1)
else()
  target_compile_definitions(vi_gpu_xlat PUBLIC VI_GPU_XLAT_HAVE_GPU=0)
endif()
if(TARGET vi::dxc)
  target_link_libraries(vi_gpu_xlat PUBLIC vi::dxc)
  target_compile_definitions(vi_gpu_xlat PUBLIC VI_GPU_XLAT_HAVE_DXC=1)
else()
  target_compile_definitions(vi_gpu_xlat PUBLIC VI_GPU_XLAT_HAVE_DXC=0)
endif()

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tool/CMakeLists.txt)
  add_subdirectory(tool)
endif()
