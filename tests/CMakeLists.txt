vi_add_test(test_core SOURCES unit/core/test_core.cpp LIBS vi_core LABELS unit)
# Phase 1 wave 0 vi_core additions (src/core). Correctness only: no test asserts timing.
foreach(t json_read csv sha256 stats)
  vi_add_test(test_core_${t} SOURCES unit/core/test_${t}.cpp LIBS vi_core LABELS unit core TIMEOUT 120)
endforeach()
# Tests that resolve vi::fs::data_dir() always get VI_NATIVE_DATA_DIR pointed into the build tree, so no test
# ever touches the real per-user data directory (%LOCALAPPDATA%/VI-Native).
foreach(t fs undo_journal)
  vi_add_test(test_core_${t} SOURCES unit/core/test_${t}.cpp LIBS vi_core LABELS unit core TIMEOUT 120
              ENVIRONMENT "VI_NATIVE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data/${t}")
endforeach()
# b2_corpus: self-test of the header-only C++ references for the gfx1030 corpus (tests/gpu_corpus/ref).
# Standalone main() (exit 0 = pass), so it is a plain executable rather than vi_add_test/vi_test_main.
add_executable(test_gpu_corpus_refs gpu_corpus/ref/ref_selftest.cpp)
target_include_directories(test_gpu_corpus_refs PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/gpu_corpus/ref)
target_link_libraries(test_gpu_corpus_refs PRIVATE vi_build_flags)
add_test(NAME test_gpu_corpus_refs COMMAND test_gpu_corpus_refs)
set_tests_properties(test_gpu_corpus_refs PROPERTIES LABELS "unit;gpu_corpus" TIMEOUT 300)
# Component test directories are added by their owners below (guarded by component options).
foreach(comp runtime gpu gpu_ext recompiler capture telemetry procctl refrender isa_bridge gpu_xlat tune tune_cli)
  string(TOUPPER ${comp} COMP_UP)
  if(VI_BUILD_${COMP_UP} AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/${comp}/CMakeLists.txt)
    add_subdirectory(unit/${comp})
  endif()
endforeach()
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/integration/CMakeLists.txt)
  add_subdirectory(integration)
endif()
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/python/CMakeLists.txt)
  add_subdirectory(python)
endif()
