# vi_gpu_ext: platform extensions around D3D12 on the target machine (XeSS SDK, DirectStorage, DXCore/NPU
# enumeration, frame pacing). Deliberately independent of vi_gpu: it owns a minimal D3D12 device helper.
if(NOT TARGET vi::agility_sdk)
  message(WARNING "vi_gpu_ext: Agility SDK headers not found; component skipped")
  return()
endif()

# Frame-time statistics live in vi_core (vi/core/frame_stats.h); include/vi/gpu_ext/frame_stats.h re-exports them.
add_library(vi_gpu_ext STATIC
  d3d12_context.cpp
  dstorage_probe.cpp
  frame_pacing.cpp
  npu_probe.cpp
  probe.cpp
  win_util.cpp
  xess_probe.cpp)
target_include_directories(vi_gpu_ext PUBLIC include PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# Import libs are OS components only (d3d12/dxgi/dxcore/dwmapi/version are in System32; dxguid is static).
target_link_libraries(vi_gpu_ext
  PUBLIC vi_core vi::agility_sdk
  PRIVATE d3d12 dxgi dxguid dxcore dwmapi version)

# Vendor SDKs: headers only. Their DLLs are loaded at runtime with LoadLibraryExW from the exe directory,
# so a missing DLL degrades to a {"dll_present": false} report instead of a process that cannot start.
if(TARGET vi::xess)
  target_include_directories(vi_gpu_ext SYSTEM PRIVATE $<TARGET_PROPERTY:vi::xess,INTERFACE_INCLUDE_DIRECTORIES>)
  target_compile_definitions(vi_gpu_ext PRIVATE VI_GPU_EXT_HAVE_XESS=1)
else()
  message(STATUS "vi_gpu_ext: XeSS SDK not found; XeSS probe reports unavailable")
endif()
if(TARGET vi::directstorage)
  target_include_directories(vi_gpu_ext SYSTEM PRIVATE
    $<TARGET_PROPERTY:vi::directstorage,INTERFACE_INCLUDE_DIRECTORIES>)
  target_compile_definitions(vi_gpu_ext PRIVATE VI_GPU_EXT_HAVE_DSTORAGE=1)
else()
  message(STATUS "vi_gpu_ext: DirectStorage SDK not found; DirectStorage probe reports unavailable")
endif()

# ---- runtime DLL deployment ---------------------------------------------------------------------------
# vi_copy_runtime_dlls() copies vi::xess's VI_RUNTIME_DLLS (a configure-time glob in cmake/ViDeps.cmake).
# Verify the glob really contains the XeSS 3 runtime DLLs this component loads; anything it misses is
# copied by vi_gpu_ext_deploy() itself so tests never silently run without the SDK.
set(VI_GPU_EXT_XESS_DLLS libxess.dll libxess_fg.dll libxell.dll)
set(VI_GPU_EXT_EXTRA_DLLS "" CACHE INTERNAL "")
if(TARGET vi::xess)
  get_target_property(_vi_xess_globbed vi::xess VI_RUNTIME_DLLS)
  set(_vi_globbed_names "")
  foreach(_d IN LISTS _vi_xess_globbed)
    get_filename_component(_n "${_d}" NAME)
    list(APPEND _vi_globbed_names "${_n}")
  endforeach()
  set(_vi_extra "")
  foreach(_n IN LISTS VI_GPU_EXT_XESS_DLLS)
    if(NOT _n IN_LIST _vi_globbed_names)
      file(GLOB_RECURSE _vi_found "${VI_THIRD_PARTY}/xess/bin/${_n}")
      if(_vi_found)
        list(GET _vi_found 0 _vi_found)
        list(APPEND _vi_extra "${_vi_found}")
      endif()
    endif()
  endforeach()
  if(_vi_extra)
    message(WARNING "vi_gpu_ext: ViDeps.cmake XeSS glob misses ${_vi_extra}; copying them via vi_gpu_ext_deploy()")
  else()
    message(STATUS "vi_gpu_ext: XeSS runtime DLLs covered by vi::xess VI_RUNTIME_DLLS (${_vi_globbed_names})")
  endif()
  set(VI_GPU_EXT_EXTRA_DLLS "${_vi_extra}" CACHE INTERNAL "")
endif()

# vi_gpu_ext_deploy(<exe-target>): vi_copy_runtime_dlls + any XeSS DLL the shared glob missed.
function(vi_gpu_ext_deploy target)
  vi_copy_runtime_dlls(${target})
  if(VI_GPU_EXT_EXTRA_DLLS)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${VI_GPU_EXT_EXTRA_DLLS} $<TARGET_FILE_DIR:${target}>/
      VERBATIM)
  endif()
endfunction()
