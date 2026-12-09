# Imported targets for verified, pinned vendor dependencies (see config/deps.lock.json).
# Every target is optional: components check `TARGET vi::xxx` and degrade (or skip tests) when absent.

set(_tp ${VI_THIRD_PARTY})

# Copies runtime DLLs next to an executable (post-build). Agility SDK DLLs go to <exe>/D3D12/.
function(vi_copy_runtime_dlls target)
  if(TARGET vi::agility_sdk)
    get_target_property(_dlls vi::agility_sdk VI_RUNTIME_DLLS)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${target}>/D3D12
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_dlls} $<TARGET_FILE_DIR:${target}>/D3D12/
      VERBATIM)
  endif()
  foreach(dep vi::dxc vi::directstorage vi::pix vi::xess)
    if(TARGET ${dep})
      get_target_property(_dlls ${dep} VI_RUNTIME_DLLS)
      if(_dlls)
        add_custom_command(TARGET ${target} POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_dlls} $<TARGET_FILE_DIR:${target}>/
          VERBATIM)
      endif()
    endif()
  endforeach()
endfunction()

# ---- D3D12 Agility SDK (Microsoft.Direct3D.D3D12) ----
set(_ag ${_tp}/agility_sdk/build/native)
if(EXISTS ${_ag}/include/d3d12.h)
  add_library(vi::agility_sdk INTERFACE IMPORTED GLOBAL)
  target_include_directories(vi::agility_sdk INTERFACE ${_ag}/include ${_ag}/include/d3dx12)
  file(GLOB _ag_dlls ${_ag}/bin/x64/*.dll)
  set_target_properties(vi::agility_sdk PROPERTIES VI_RUNTIME_DLLS "${_ag_dlls}")
  # D3D12SDKVersion must match the redistributed D3D12Core.dll; parse it from the header.
  file(STRINGS ${_ag}/include/d3d12.h _sdkver REGEX "^#define[ \t]+D3D12_SDK_VERSION[ \t]")
  string(REGEX REPLACE ".*D3D12_SDK_VERSION[ \t]+\\(?[ \t]*([0-9]+).*" "\\1" VI_D3D12_SDK_VERSION "${_sdkver}")
  set(VI_D3D12_SDK_VERSION ${VI_D3D12_SDK_VERSION} CACHE INTERNAL "")
  target_compile_definitions(vi::agility_sdk INTERFACE VI_D3D12_SDK_VERSION=${VI_D3D12_SDK_VERSION})
  message(STATUS "VI: Agility SDK found (D3D12_SDK_VERSION=${VI_D3D12_SDK_VERSION})")
else()
  message(STATUS "VI: Agility SDK NOT found (run tools/fetch_deps.py)")
endif()

# ---- DirectX Shader Compiler (Microsoft.Direct3D.DXC) ----
set(_dxc ${_tp}/dxc/build/native)
if(EXISTS ${_dxc}/include/dxcapi.h)
  add_library(vi::dxc INTERFACE IMPORTED GLOBAL)
  target_include_directories(vi::dxc INTERFACE ${_dxc}/include)
  target_link_libraries(vi::dxc INTERFACE ${_dxc}/lib/x64/dxcompiler.lib)
  file(GLOB _dxc_dlls ${_dxc}/bin/x64/dxcompiler.dll ${_dxc}/bin/x64/dxil.dll)
  set_target_properties(vi::dxc PROPERTIES VI_RUNTIME_DLLS "${_dxc_dlls}")
  set(VI_DXC_EXE ${_dxc}/bin/x64/dxc.exe CACHE INTERNAL "")
  message(STATUS "VI: DXC found (${VI_DXC_EXE})")
endif()

# ---- DirectStorage (Microsoft.Direct3D.DirectStorage) ----
set(_ds ${_tp}/directstorage/native)
if(EXISTS ${_ds}/include/dstorage.h)
  add_library(vi::directstorage INTERFACE IMPORTED GLOBAL)
  target_include_directories(vi::directstorage INTERFACE ${_ds}/include)
  target_link_libraries(vi::directstorage INTERFACE ${_ds}/lib/x64/dstorage.lib)
  file(GLOB _ds_dlls ${_ds}/bin/x64/*.dll)
  set_target_properties(vi::directstorage PROPERTIES VI_RUNTIME_DLLS "${_ds_dlls}")
  message(STATUS "VI: DirectStorage found")
endif()

# ---- WinPixEventRuntime ----
set(_pix ${_tp}/pix)
if(EXISTS ${_pix}/Include/WinPixEventRuntime/pix3.h)
  add_library(vi::pix INTERFACE IMPORTED GLOBAL)
  target_include_directories(vi::pix INTERFACE ${_pix}/Include)
  target_link_libraries(vi::pix INTERFACE ${_pix}/bin/x64/WinPixEventRuntime.lib)
  target_compile_definitions(vi::pix INTERFACE USE_PIX)
  set_target_properties(vi::pix PROPERTIES VI_RUNTIME_DLLS "${_pix}/bin/x64/WinPixEventRuntime.dll")
  message(STATUS "VI: WinPixEventRuntime found")
endif()

# ---- Intel XeSS SDK (layout discovered at configure time; loaded dynamically at runtime) ----
file(GLOB_RECURSE _xess_hdr ${_tp}/xess/*/xess.h)
if(_xess_hdr)
  list(GET _xess_hdr 0 _xh)
  get_filename_component(_xinc ${_xh} DIRECTORY)
  get_filename_component(_xinc ${_xinc} DIRECTORY)
  add_library(vi::xess INTERFACE IMPORTED GLOBAL)
  target_include_directories(vi::xess INTERFACE ${_xinc})
  file(GLOB_RECURSE _xess_dlls ${_tp}/xess/*libxess*.dll ${_tp}/xess/*libxess_fg*.dll ${_tp}/xess/*libxell*.dll)
  set_target_properties(vi::xess PROPERTIES VI_RUNTIME_DLLS "${_xess_dlls}")
  message(STATUS "VI: XeSS SDK found (${_xinc})")
endif()

# ---- Zydis (built from audited source) ----
if(EXISTS ${_tp}/zydis/CMakeLists.txt)
  set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
  set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
  set(ZYDIS_BUILD_MAN OFF CACHE BOOL "" FORCE)
  set(ZYDIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(ZYDIS_FEATURE_ENCODER ON CACHE BOOL "" FORCE)
  add_subdirectory(${_tp}/zydis ${CMAKE_BINARY_DIR}/third_party/zydis EXCLUDE_FROM_ALL SYSTEM)
  message(STATUS "VI: Zydis found")
endif()
