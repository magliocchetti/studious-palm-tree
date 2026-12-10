# vi_telemetry: unelevated power / clock / utilisation sampler + environment fingerprint (Phase 1 wave 1, Track A).
# Sources: EMI (RAPL energy), IGCL (GPU energy / clocks / activity), PDH (CPU + GPU engine counters), battery,
# power-mode notifications. Every source works without elevation (docs/research/2026-12-09_phase1_research.json).
if(NOT TARGET vi_runtime)
  message(WARNING "vi_telemetry needs vi_runtime (VI_BUILD_RUNTIME=ON); component skipped")
  return()
endif()

add_library(vi_telemetry STATIC
  battery.cpp
  emi.cpp
  environment.cpp
  igcl.cpp
  log.cpp
  pdh_source.cpp
  power_watch.cpp
  sampler.cpp
  summarize.cpp
  win_util.cpp)
target_include_directories(vi_telemetry PUBLIC include PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# Import libraries of OS components only: setupapi (device interfaces, DIREG_DRV), pdh, powrprof
# (CallNtPowerInformation, power notifications), wintrust (WinVerifyTrust / CryptCATAdmin*), version
# (GetFileVersionInfoW), gdi32 (D3DKMT*), user32 (EnumDisplay*), dxgi, uuid (GUID_ACDC_POWER_SOURCE), advapi32.
target_link_libraries(vi_telemetry
  PUBLIC vi_core vi_runtime
  PRIVATE setupapi pdh powrprof wintrust version gdi32 user32 dxgi uuid advapi32)

# IGCL: igcl_api.h from the promoted PresentMon v2.6.1 (Intel licence, header only, git-ignored third_party/,
# never committed). Without it IgclSource compiles out and reports itself unavailable. SYSTEM keeps the vendor
# header out of our /W4 warning budget. The runtime ControlLib.dll is never linked: it is Authenticode-verified and
# loaded from System32 at run time.
set(VI_TELEMETRY_IGCL_DIR ${VI_THIRD_PARTY}/GameTechDev__PresentMon/IntelPresentMon/ControlLib/igcl)
if(EXISTS ${VI_TELEMETRY_IGCL_DIR}/igcl_api.h)
  target_include_directories(vi_telemetry SYSTEM PRIVATE ${VI_TELEMETRY_IGCL_DIR})
  target_compile_definitions(vi_telemetry PRIVATE VI_TELEMETRY_HAVE_IGCL=1)
  message(STATUS "vi_telemetry: IGCL header found (PresentMon igcl_api.h)")
else()
  target_compile_definitions(vi_telemetry PRIVATE VI_TELEMETRY_HAVE_IGCL=0)
  message(STATUS "vi_telemetry: igcl_api.h NOT found; IGCL source compiled out")
endif()

# CLI: vi_telemetry_probe --list-sources | --env | --seconds N [...]
add_executable(vi_telemetry_probe tool/vi_telemetry_probe.cpp)
target_link_libraries(vi_telemetry_probe PRIVATE vi_telemetry)
