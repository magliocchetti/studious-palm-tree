# vi_gpu_ext tests (label: gpu). Every executable creates (or may create) a D3D12 device, so each one
# exports the Agility SDK symbols once (VI_D3D12_AGILITY_SDK_EXPORTS in its main TU) and gets the
# Agility / DirectStorage / XeSS runtime DLLs copied next to it.
if(NOT TARGET vi_gpu_ext)
  return()
endif()

foreach(t xess dstorage npu frame_pacing probe)
  vi_add_test(test_gpu_ext_${t} SOURCES test_${t}.cpp LIBS vi_gpu_ext LABELS gpu)
  target_include_directories(test_gpu_ext_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  vi_gpu_ext_deploy(test_gpu_ext_${t})
endforeach()

# When the SDK ships the three XeSS runtime DLLs, deployment next to the exe is asserted (a broken copy
# step must fail, not skip); without them the XeSS tests skip.
if(TARGET vi::xess)
  get_target_property(_vi_t_xess vi::xess VI_RUNTIME_DLLS)
  set(_vi_t_names "")
  foreach(_d IN LISTS _vi_t_xess VI_GPU_EXT_EXTRA_DLLS)
    get_filename_component(_n "${_d}" NAME)
    list(APPEND _vi_t_names "${_n}")
  endforeach()
  set(_vi_t_all TRUE)
  foreach(_n libxess.dll libxess_fg.dll libxell.dll)
    if(NOT _n IN_LIST _vi_t_names)
      set(_vi_t_all FALSE)
    endif()
  endforeach()
  if(_vi_t_all)
    target_compile_definitions(test_gpu_ext_xess PRIVATE VI_TEST_EXPECT_XESS_DLLS=1)
  endif()
endif()

# The frame pacing test opens a (non-activating) window; keep it from overlapping other GPU tests when
# ctest runs in parallel.
set_tests_properties(test_gpu_ext_frame_pacing PROPERTIES RUN_SERIAL TRUE)
