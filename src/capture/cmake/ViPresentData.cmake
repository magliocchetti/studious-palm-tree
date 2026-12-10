# ViPresentData.cmake — stages and builds the pinned PresentMon subset vi_capture uses (included from
# src/capture/CMakeLists.txt). docs/PHASE1_DESIGN.md "capture" (1)-(2), adapted to PresentMon v2.6.1 (OA-2).
#
# Outputs (in the including scope):
#   VI_CAPTURE_HAVE_PM   ON when the subset was staged, verified and the vendored targets exist.
#   VI_PM_SUBSET         <build>/pm_subset (the ONLY PresentMon include root; the upstream tree never is one).
#   VI_PM_ROOT           third_party/GameTechDev__PresentMon.
#   VI_PM_COMMIT         pinned upstream commit, from config/pm_subset.lock.json.
#   targets vi_pm_presentdata, vi_pm_metrics (STATIC, vendored code, warnings off) and the function
#   vi_pm_apply_vendored_settings(<target>) for code that includes the vendored headers.
#
# Guards, both FATAL_ERROR (nothing is compiled from an unverified tree):
#   (a) the files selected by the lock's "selection" rules are exactly the lock's "files", and every STAGED
#       copy has the locked sha256 (generate the lock with src/capture/tools/pm_subset_lock.py --update);
#   (b) include closure: every #include "..." of a staged file, and every #include <...> whose first path
#       segment is PresentData/ or IntelPresentMon/, resolves to a file inside pm_subset.

set(VI_PM_ROOT "${VI_THIRD_PARTY}/GameTechDev__PresentMon")
set(VI_PM_SUBSET "${CMAKE_BINARY_DIR}/pm_subset")
set(VI_PM_LOCK "${CMAKE_SOURCE_DIR}/config/pm_subset.lock.json")
set(VI_PM_SHIM_DIR "${CMAKE_CURRENT_LIST_DIR}/../pm_shim")
cmake_path(NORMAL_PATH VI_PM_SHIM_DIR)
set(VI_CAPTURE_HAVE_PM OFF)
set(VI_PM_COMMIT "")

# VI_CAPTURE_WITHOUT_PRESENTMON: build as if PresentMon were absent (exercises the fallback below in CI-like
# checks; never needed otherwise).
option(VI_CAPTURE_WITHOUT_PRESENTMON "Build vi_capture as if third_party/GameTechDev__PresentMon were absent" OFF)
if(VI_CAPTURE_WITHOUT_PRESENTMON OR NOT EXISTS "${VI_PM_ROOT}/PresentData/PresentMonTraceConsumer.hpp")
  message(STATUS "vi_capture: PresentMon subset not used (third_party/GameTechDev__PresentMon absent, or "
                 "VI_CAPTURE_WITHOUT_PRESENTMON): building the privilege probe and CLI stub only; "
                 "test_capture_gold_etl will skip")
  return()
endif()
if(NOT EXISTS "${VI_PM_LOCK}")
  message(FATAL_ERROR "vi_capture: config/pm_subset.lock.json is missing; review the upstream tree and run "
                      ".venv/Scripts/python.exe -I src/capture/tools/pm_subset_lock.py --update")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VI_PM_LOCK}")

# ---- read the lock ----------------------------------------------------------------------------------------
file(READ "${VI_PM_LOCK}" _vi_lock)
macro(_vi_lock_get out)
  string(JSON ${out} ERROR_VARIABLE _vi_json_err GET "${_vi_lock}" ${ARGN})
  if(_vi_json_err)
    message(FATAL_ERROR "vi_capture: config/pm_subset.lock.json: ${_vi_json_err}")
  endif()
endmacro()
macro(_vi_lock_len out)
  string(JSON ${out} ERROR_VARIABLE _vi_json_err LENGTH "${_vi_lock}" ${ARGN})
  if(_vi_json_err)
    message(FATAL_ERROR "vi_capture: config/pm_subset.lock.json: ${_vi_json_err}")
  endif()
endmacro()

_vi_lock_get(_vi_schema schema)
if(NOT _vi_schema EQUAL 1)
  message(FATAL_ERROR "vi_capture: config/pm_subset.lock.json: unsupported schema ${_vi_schema}")
endif()
_vi_lock_get(VI_PM_COMMIT upstream commit)
if(NOT VI_PM_COMMIT MATCHES "^[0-9a-f]+$")
  message(FATAL_ERROR "vi_capture: config/pm_subset.lock.json: upstream.commit is not a hex commit id")
endif()

# Locked files: relative path -> sha256.
set(_vi_locked "")
_vi_lock_len(_vi_nfiles files)
if(_vi_nfiles EQUAL 0)
  message(FATAL_ERROR "vi_capture: config/pm_subset.lock.json lists no files")
endif()
math(EXPR _vi_last "${_vi_nfiles} - 1")
foreach(_i RANGE ${_vi_last})
  string(JSON _rel ERROR_VARIABLE _vi_json_err MEMBER "${_vi_lock}" files ${_i})
  if(_vi_json_err)
    message(FATAL_ERROR "vi_capture: config/pm_subset.lock.json: ${_vi_json_err}")
  endif()
  _vi_lock_get(_sha files "${_rel}")
  if(NOT _sha MATCHES "^[0-9a-f]+$" OR NOT _rel MATCHES "^[A-Za-z0-9_./-]+$" OR _rel MATCHES "(^|/)\\.\\.(/|$)")
    message(FATAL_ERROR "vi_capture: config/pm_subset.lock.json: malformed entry '${_rel}'")
  endif()
  string(MAKE_C_IDENTIFIER "${_rel}" _key)
  if(DEFINED _vi_sha_${_key})
    message(FATAL_ERROR "vi_capture: config/pm_subset.lock.json: '${_rel}' collides with another entry")
  endif()
  set(_vi_sha_${_key} "${_sha}")
  list(APPEND _vi_locked "${_rel}")
endforeach()
list(SORT _vi_locked)

# Selected upstream files (non-recursive globs, explicit files, excludes) -- the lock's own rules.
set(_vi_selected "")
foreach(_kind globs files exclude)
  set(_vi_sel_${_kind} "")
  _vi_lock_len(_n selection ${_kind})
  if(_n GREATER 0)
    math(EXPR _last "${_n} - 1")
    foreach(_i RANGE ${_last})
      _vi_lock_get(_item selection ${_kind} ${_i})
      list(APPEND _vi_sel_${_kind} "${_item}")
    endforeach()
  endif()
endforeach()
foreach(_pattern IN LISTS _vi_sel_globs)
  file(GLOB _hits LIST_DIRECTORIES false RELATIVE "${VI_PM_ROOT}" "${VI_PM_ROOT}/${_pattern}")
  list(APPEND _vi_selected ${_hits})
endforeach()
foreach(_rel IN LISTS _vi_sel_files)
  if(NOT EXISTS "${VI_PM_ROOT}/${_rel}" OR IS_DIRECTORY "${VI_PM_ROOT}/${_rel}")
    message(FATAL_ERROR "vi_capture: selected PresentMon file is missing: ${_rel}")
  endif()
  list(APPEND _vi_selected "${_rel}")
endforeach()
list(REMOVE_DUPLICATES _vi_selected)
if(_vi_sel_exclude)
  list(REMOVE_ITEM _vi_selected ${_vi_sel_exclude})
endif()
list(SORT _vi_selected)

if(NOT _vi_selected STREQUAL _vi_locked)
  set(_extra ${_vi_selected})
  list(REMOVE_ITEM _extra ${_vi_locked})
  set(_missing ${_vi_locked})
  list(REMOVE_ITEM _missing ${_vi_selected})
  message(FATAL_ERROR "vi_capture: PresentMon subset differs from config/pm_subset.lock.json\n"
                      "  selected but not locked: ${_extra}\n  locked but not selected: ${_missing}\n"
                      "Review the upstream change, then run src/capture/tools/pm_subset_lock.py --update.")
endif()

# ---- stage: upstream files, then the shim overlay ----------------------------------------------------------
file(GLOB_RECURSE _vi_shims LIST_DIRECTORIES false RELATIVE "${VI_PM_SHIM_DIR}" "${VI_PM_SHIM_DIR}/*")
list(SORT _vi_shims)
# File names are case-insensitive here: a shim whose path differs from a locked file's only in case (e.g.
# presentdata/debug.hpp) would overwrite that file in the staged tree, so compare case-folded paths.
set(_vi_locked_folded "")
foreach(_rel IN LISTS _vi_locked)
  string(TOLOWER "${_rel}" _folded)
  list(APPEND _vi_locked_folded "${_folded}")
endforeach()
foreach(_rel IN LISTS _vi_shims)
  string(TOLOWER "${_rel}" _folded)
  if(_folded IN_LIST _vi_locked_folded)
    message(FATAL_ERROR "vi_capture: shim ${_rel} would overwrite a locked upstream file")
  endif()
endforeach()

# Remove anything a previous configure staged that is no longer part of the subset.
if(EXISTS "${VI_PM_SUBSET}")
  file(GLOB_RECURSE _old LIST_DIRECTORIES false RELATIVE "${VI_PM_SUBSET}" "${VI_PM_SUBSET}/*")
  foreach(_rel IN LISTS _old)
    if(NOT _rel IN_LIST _vi_locked AND NOT _rel IN_LIST _vi_shims)
      file(REMOVE "${VI_PM_SUBSET}/${_rel}")
    endif()
  endforeach()
endif()

foreach(_rel IN LISTS _vi_locked)
  get_filename_component(_dir "${VI_PM_SUBSET}/${_rel}" DIRECTORY)
  file(MAKE_DIRECTORY "${_dir}")
  file(COPY_FILE "${VI_PM_ROOT}/${_rel}" "${VI_PM_SUBSET}/${_rel}" ONLY_IF_DIFFERENT)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VI_PM_ROOT}/${_rel}")
endforeach()
foreach(_rel IN LISTS _vi_shims)
  get_filename_component(_dir "${VI_PM_SUBSET}/${_rel}" DIRECTORY)
  file(MAKE_DIRECTORY "${_dir}")
  file(COPY_FILE "${VI_PM_SHIM_DIR}/${_rel}" "${VI_PM_SUBSET}/${_rel}" ONLY_IF_DIFFERENT)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VI_PM_SHIM_DIR}/${_rel}")
endforeach()
# Guard (a): hash what will actually be compiled -- the staged copies, after the shim overlay -- not only the
# upstream sources.
foreach(_rel IN LISTS _vi_locked)
  file(SHA256 "${VI_PM_SUBSET}/${_rel}" _have)
  string(MAKE_C_IDENTIFIER "${_rel}" _key)
  if(NOT _have STREQUAL "${_vi_sha_${_key}}")
    message(FATAL_ERROR "vi_capture: sha256 mismatch for PresentMon file ${_rel}\n"
                        "  locked ${_vi_sha_${_key}}\n  staged ${_have}\n"
                        "Review the upstream change, then run src/capture/tools/pm_subset_lock.py --update.")
  endif()
endforeach()

# ---- guard (b): include closure ------------------------------------------------------------------------------
# Windows file names are case-insensitive (mc/MetricsCalculator.h includes "../qpc.h" for Qpc.h; GpuTrace.hpp
# uses "etw/..."), and TraceLogging.cpp writes "ETW\Nvidia_PCL.h": EXISTS is case-insensitive on this
# platform, and backslashes are normalised first. A '//' before '#include' on the line skips it (a comment).
set(_vi_closure_errors "")
foreach(_rel IN LISTS _vi_locked _vi_shims)
  if(NOT _rel MATCHES "\\.(h|hpp|cpp)$")
    continue()
  endif()
  get_filename_component(_reldir "${_rel}" DIRECTORY)
  file(STRINGS "${VI_PM_SUBSET}/${_rel}" _lines REGEX "#[ \t]*include")
  foreach(_line IN LISTS _lines)
    set(_target "")
    set(_quoted OFF)
    if(_line MATCHES "^[^/]*#[ \t]*include[ \t]*\"([^\"]+)\"")
      set(_target "${CMAKE_MATCH_1}")
      set(_quoted ON)
    elseif(_line MATCHES "^[^/]*#[ \t]*include[ \t]*<([^>]+)>")
      set(_target "${CMAKE_MATCH_1}")
    else()
      continue()
    endif()
    string(REPLACE "\\" "/" _target "${_target}")
    if(NOT _quoted)
      string(TOLOWER "${_target}" _lower)
      if(NOT _lower MATCHES "^(presentdata|intelpresentmon)/")
        continue()  # a system / standard header
      endif()
      set(_candidates "${_target}")
    else()
      # MSVC: the including file's directory first, then the include path (pm_subset is the only one).
      if(_reldir)
        set(_candidates "${_reldir}/${_target}" "${_target}")
      else()
        set(_candidates "${_target}")
      endif()
    endif()
    set(_found OFF)
    foreach(_c IN LISTS _candidates)
      cmake_path(SET _norm NORMALIZE "${_c}")
      if(_norm MATCHES "^\\.\\./" OR _norm STREQUAL ".." OR IS_ABSOLUTE "${_norm}")
        list(APPEND _vi_closure_errors "${_rel}: '${_target}' resolves outside pm_subset")
        set(_found ON)  # already reported
        break()
      endif()
      if(EXISTS "${VI_PM_SUBSET}/${_norm}" AND NOT IS_DIRECTORY "${VI_PM_SUBSET}/${_norm}")
        set(_found ON)
        break()
      endif()
    endforeach()
    if(NOT _found)
      list(APPEND _vi_closure_errors "${_rel}: '${_target}' is not inside pm_subset")
    endif()
  endforeach()
endforeach()
if(_vi_closure_errors)
  list(JOIN _vi_closure_errors "\n  " _msg)
  message(FATAL_ERROR "vi_capture: PresentMon include closure check failed:\n  ${_msg}")
endif()

list(LENGTH _vi_locked _n_locked)
list(LENGTH _vi_shims _n_shims)
message(STATUS "vi_capture: PresentMon ${VI_PM_COMMIT} subset staged and verified "
               "(${_n_locked} locked files, ${_n_shims} shims, include closure OK)")

# ---- vendored targets ---------------------------------------------------------------------------------------
# Settings for every TU that includes the vendored headers. Mirrors PresentData.vcxproj (_WIN32_WINNT 0x0601,
# NTDDI_VERSION 0x06010000, WIN32_LEAN_AND_MEAN) plus NOMINMAX/UNICODE. vi_build_flags is deliberately NOT
# linked: its _WIN32_WINNT=0x0A00 would clash with these and with win/WinAPI.h:4's unconditional
# `#define _WIN32_WINNT 0x0603`.
function(vi_pm_apply_vendored_settings tgt)
  target_compile_definitions(${tgt} PRIVATE
    _WIN32_WINNT=0x0601 NTDDI_VERSION=0x06010000 WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
  target_compile_features(${tgt} PRIVATE cxx_std_23)
endfunction()

set(_pd "${VI_PM_SUBSET}/PresentData")
set(_cu "${VI_PM_SUBSET}/IntelPresentMon/CommonUtilities")
# The 8 translation units of PresentData/PresentData.vcxproj:372-379 (v2.6.1 has no PresentData/CMakeLists.txt).
add_library(vi_pm_presentdata STATIC
  ${_pd}/Debug.cpp
  ${_pd}/GpuTrace.cpp
  ${_pd}/InterPresentActivity.cpp
  ${_pd}/NvidiaTraceConsumer.cpp
  ${_pd}/PresentMonTraceConsumer.cpp
  ${_pd}/TraceConsumer.cpp
  ${_pd}/PresentMonTraceSession.cpp
  ${_pd}/TraceLogging.cpp)
set(_vi_mc_sources "")
foreach(_rel IN LISTS _vi_locked)
  if(_rel MATCHES "^IntelPresentMon/CommonUtilities/mc/[^/]+\\.cpp$")
    list(APPEND _vi_mc_sources "${VI_PM_SUBSET}/${_rel}")
  endif()
endforeach()
add_library(vi_pm_metrics STATIC ${_vi_mc_sources} ${_cu}/Hash.cpp ${_cu}/Qpc.cpp)

foreach(_t vi_pm_presentdata vi_pm_metrics)
  vi_pm_apply_vendored_settings(${_t})
  # Vendored code is validated by the gold-ETL test, not by this project's warning policy: /W0 (win/WinAPI.h:4
  # redefines _WIN32_WINNT, C4005, and upstream builds at its own warning level).
  target_compile_options(${_t} PRIVATE /W0 /permissive- /EHsc /utf-8)
  target_include_directories(${_t} PRIVATE "${VI_PM_SUBSET}")
  # advapi32: StartTrace/ControlTrace/OpenTrace/ProcessTrace/EnableTraceEx2; tdh: TdhGetEventInformation.
  target_link_libraries(${_t} PUBLIC advapi32 tdh)
endforeach()
# PresentData uses Hash.cpp/Qpc.cpp; the metrics code uses PresentData types. CMake resolves the cycle
# between the two static libraries by repeating them on the link line.
target_link_libraries(vi_pm_presentdata PUBLIC vi_pm_metrics)
target_link_libraries(vi_pm_metrics PUBLIC vi_pm_presentdata)

set(VI_CAPTURE_HAVE_PM ON)
