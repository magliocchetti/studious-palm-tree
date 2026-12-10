# hw_probe: one-shot machine probe (CPU topology/ISA, D3D12 caps, gpu_ext platform extensions, Phase 1 facts) that
# writes the raw JSON behind config/hardware_profile.json. Build lines moved verbatim from tools/CMakeLists.txt in
# Phase 1 wave 0 (only the source path is now relative to this directory); tools/CMakeLists.txt keeps the
# guarding condition and is frozen after wave 0, so later hw_probe work edits only this file.
# Phase 1 wave 2 (hw_probe_p1, docs/PHASE1_DESIGN.md): the "phase1" section (phase1.cpp, phase1_gpu.cpp, shaders/).
if(NOT TARGET vi_gpu OR NOT VI_DXC_EXE)
  message(WARNING "VI: hw_probe skipped (needs vi_gpu and the pinned DXC)")
  return()
endif()

# ---- build-time HLSL -> DXIL for the phase1 D3D12 probes (cmake/ViShaders.cmake) ------------------------------
# name | profile | entry [| source basename]. EXTRA_ARGS apply to a whole vi_compile_hlsl call, so each
# distinct DXC option set is its own call (the two denormal variants compile the SAME source).
set(HW_PROBE_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/shaders)
set(HW_PROBE_SHADER_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/hw_probe_shaders)
vi_compile_hlsl(HW_PROBE_SHADERS_PLAIN
  GEN_DIR ${HW_PROBE_SHADER_GEN_DIR}
  SOURCE_DIR ${HW_PROBE_SHADER_DIR}
  SHADERS
    "wave_lanes_cs|cs_6_6|main"   # no attribute: the driver picks the wave width
    "wave32_cs|cs_6_6|main"       # [WaveSize(32)]
    "gs_64k_cs|cs_6_10|main"      # [GroupSharedLimit(65536)], 64 KiB static usage
    "gs_48k_cs|cs_6_10|main"      # [GroupSharedLimit(49152)]
    "gs_40k_cs|cs_6_10|main")     # [GroupSharedLimit(40960)]
vi_compile_hlsl(HW_PROBE_SHADERS_DENORM_PRESERVE
  GEN_DIR ${HW_PROBE_SHADER_GEN_DIR}
  SOURCE_DIR ${HW_PROBE_SHADER_DIR}
  SHADERS "float_denorm_preserve_cs|cs_6_6|main|float_denorm_cs"
  EXTRA_ARGS -denorm preserve)
vi_compile_hlsl(HW_PROBE_SHADERS_DENORM_FTZ
  GEN_DIR ${HW_PROBE_SHADER_GEN_DIR}
  SOURCE_DIR ${HW_PROBE_SHADER_DIR}
  SHADERS "float_denorm_ftz_cs|cs_6_6|main|float_denorm_cs"
  EXTRA_ARGS -denorm ftz)
vi_compile_hlsl(HW_PROBE_SHADERS_F16
  GEN_DIR ${HW_PROBE_SHADER_GEN_DIR}
  SOURCE_DIR ${HW_PROBE_SHADER_DIR}
  SHADERS "float16_nan_cs|cs_6_6|main"
  EXTRA_ARGS -enable-16bit-types)

add_executable(hw_probe main.cpp phase1.cpp phase1_gpu.cpp
  ${HW_PROBE_SHADERS_PLAIN} ${HW_PROBE_SHADERS_DENORM_PRESERVE} ${HW_PROBE_SHADERS_DENORM_FTZ} ${HW_PROBE_SHADERS_F16})
target_include_directories(hw_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${HW_PROBE_SHADER_GEN_DIR})
target_link_libraries(hw_probe PRIVATE vi_runtime vi_gpu vi_gpu_ext vi::agility_sdk)
vi_gpu_ext_deploy(hw_probe)   # = vi_copy_runtime_dlls + XeSS DLLs the shared glob misses

# Phase 1 wave-1 libraries are linked when their targets exist (src/ is configured before tools/); otherwise the
# matching phase1 section reports "component absent".
foreach(_hwp_comp capture telemetry procctl)
  string(TOUPPER ${_hwp_comp} _hwp_up)
  if(TARGET vi_${_hwp_comp})
    target_link_libraries(hw_probe PRIVATE vi_${_hwp_comp})
    target_compile_definitions(hw_probe PRIVATE VI_HW_PROBE_HAVE_${_hwp_up}=1)
  else()
    target_compile_definitions(hw_probe PRIVATE VI_HW_PROBE_HAVE_${_hwp_up}=0)
    message(STATUS "VI: hw_probe phase1.${_hwp_comp} will report 'component absent' (no vi_${_hwp_comp} target)")
  endif()
endforeach()

# ---- tests -------------------------------------------------------------------------------------------------------
# hw_probe_phase1_smoke (W2 must-run): runs `hw_probe --only phase1 --no-bench --out <bin>/phase1.json` and checks
# exit code 0 and every phase1 schema key (the schema lives in render_profile.py, shared with
# tests/python/test_hw_probe_phase1.py). Correctness only: no timing is asserted. It creates a D3D12 device and runs
# tiny compute kernels, hence LABELS gpu + RUN_SERIAL.
if(VI_BUILD_TESTS AND EXISTS "${VI_PYTHON}")
  add_test(NAME hw_probe_phase1_smoke
           COMMAND ${VI_PYTHON} -I ${CMAKE_CURRENT_SOURCE_DIR}/phase1_smoke.py
                   --exe $<TARGET_FILE:hw_probe> --out ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/phase1.json
           WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
  set_tests_properties(hw_probe_phase1_smoke PROPERTIES
    LABELS "gpu" RUN_SERIAL TRUE TIMEOUT 600
    ENVIRONMENT "VI_NATIVE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data")
elseif(VI_BUILD_TESTS)
  message(STATUS "VI: ${VI_PYTHON} not found; hw_probe_phase1_smoke not registered")
endif()
