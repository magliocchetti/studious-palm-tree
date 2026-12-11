# vi_gpu_xlat command-line tool (b2_backend). The library owns the target name `vi_gpu_xlat`, so the executable
# target is `vi_gpu_xlat_cli` with OUTPUT_NAME vi_gpu_xlat (-> bin/vi_gpu_xlat.exe). The Agility exports give the
# executable an import library, named vi_gpu_xlat_cli.lib so it cannot overwrite the static library:
#   vi_gpu_xlat translate <obj> --kernel K --out k.hlsl [--dxil k.dxil] [--ir k.ir] [--run --seed N]
add_executable(vi_gpu_xlat_cli main.cpp)
set_target_properties(vi_gpu_xlat_cli PROPERTIES OUTPUT_NAME vi_gpu_xlat ARCHIVE_OUTPUT_NAME vi_gpu_xlat_cli)
target_link_libraries(vi_gpu_xlat_cli PRIVATE vi_gpu_xlat)
# --dxil / --run load dxcompiler.dll + dxil.dll (and the Agility runtime for --run) from the executable directory.
vi_copy_runtime_dlls(vi_gpu_xlat_cli)

get_property(_vi_have_tables GLOBAL PROPERTY VI_GPU_XLAT_HAVE_ISA_TABLES)
if(VI_BUILD_TESTS AND _vi_have_tables)
  # Translation only (no DXC, no device): the corpus kernel with LDS and barriers.
  add_test(NAME gpu_xlat_cli_translate
           COMMAND vi_gpu_xlat_cli translate ${PROJECT_SOURCE_DIR}/tests/gpu_corpus/out/k08_lds_reduce.o
                   --kernel k08_lds_reduce --out ${CMAKE_CURRENT_BINARY_DIR}/k08_lds_reduce.hlsl)
  set_tests_properties(gpu_xlat_cli_translate PROPERTIES LABELS "unit;gpu_xlat" TIMEOUT 60)
endif()
