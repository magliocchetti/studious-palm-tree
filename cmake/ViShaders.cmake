# Build-time HLSL -> DXIL compilation into generated C headers (embedded bytecode arrays), shared by every
# component that ships shaders (vi_gpu, refrender, gpu_xlat tests, hw_probe). Extracted unchanged from the
# Phase 0 loop in src/gpu/CMakeLists.txt so the generated headers stay byte-identical.
#
#   vi_compile_hlsl(<out_headers_var>
#                   GEN_DIR <dir>            # generated headers go here (<name>.h, array g_<name>)
#                   SOURCE_DIR <dir>         # <base>.hlsl sources, *.hlsli includes, -I path
#                   SHADERS "name|profile|entry[|base]" ...   # base defaults to name
#                   [EXTRA_ARGS <dxc args>...])               # appended before -I (e.g. -D FOO=1)
#
# Every shader compiles with the pinned DXC (VI_DXC_EXE from cmake/ViDeps.cmake): -HV 2021 -WX -O3; Debug
# adds -Zi -Qembed_debug, every other configuration strips debug info and reflection. Each output depends
# on its source, every *.hlsli in SOURCE_DIR and the compiler itself. The caller adds the returned header
# list to a target's sources and its GEN_DIR to the target's include path.
function(vi_compile_hlsl out_var)
  cmake_parse_arguments(VS "" "GEN_DIR;SOURCE_DIR" "SHADERS;EXTRA_ARGS" ${ARGN})
  if(NOT VI_DXC_EXE)
    message(FATAL_ERROR "vi_compile_hlsl: VI_DXC_EXE is not set (run tools/fetch_deps.py)")
  endif()
  if(NOT VS_GEN_DIR OR NOT VS_SOURCE_DIR OR NOT VS_SHADERS)
    message(FATAL_ERROR "vi_compile_hlsl: GEN_DIR, SOURCE_DIR and SHADERS are required")
  endif()
  if(VS_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "vi_compile_hlsl: unexpected arguments: ${VS_UNPARSED_ARGUMENTS}")
  endif()

  file(MAKE_DIRECTORY ${VS_GEN_DIR})
  file(GLOB _vs_includes ${VS_SOURCE_DIR}/*.hlsli)

  set(_vs_headers)
  foreach(entry IN LISTS VS_SHADERS)
    string(REPLACE "|" ";" parts "${entry}")
    list(LENGTH parts n_parts)
    if(n_parts LESS 3)
      message(FATAL_ERROR "vi_compile_hlsl: '${entry}' is not 'name|profile|entry[|base]'")
    endif()
    list(GET parts 0 sh_name)
    list(GET parts 1 sh_profile)
    list(GET parts 2 sh_entry)
    set(sh_base ${sh_name})
    if(n_parts GREATER 3)
      list(GET parts 3 sh_base)
    endif()
    set(sh_src ${VS_SOURCE_DIR}/${sh_base}.hlsl)
    set(sh_out ${VS_GEN_DIR}/${sh_name}.h)
    add_custom_command(
      OUTPUT ${sh_out}
      COMMAND ${VI_DXC_EXE} -nologo -T ${sh_profile} -E ${sh_entry} -HV 2021 -WX -O3
              "$<IF:$<CONFIG:Debug>,-Zi;-Qembed_debug,-Qstrip_debug;-Qstrip_reflect>"
              ${VS_EXTRA_ARGS}
              -I ${VS_SOURCE_DIR} -Fh ${sh_out} -Vn g_${sh_name} ${sh_src}
      DEPENDS ${sh_src} ${_vs_includes} ${VI_DXC_EXE}
      COMMENT "DXC ${sh_profile} ${sh_name}.hlsl"
      COMMAND_EXPAND_LISTS
      VERBATIM)
    list(APPEND _vs_headers ${sh_out})
  endforeach()
  set(${out_var} ${_vs_headers} PARENT_SCOPE)
endfunction()
