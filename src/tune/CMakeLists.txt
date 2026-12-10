# vi_tune: the orchestrator core of Track A (Phase 1 wave 2, docs/PHASE1_DESIGN.md "tune_core"): game manifests,
# settings editors + journaled settings transactions, the generic game adapter, learn-mode primitives, the run
# orchestrator, validity gates, scoring, statistics, the sweep planner and reports. Every external effect sits behind
# an interface (include/vi/tune/interfaces.h); real_backends.cpp binds them to vi_capture / vi_telemetry / vi_procctl.
# The vi_tune command-line tool is a separate component (tools/vi_tune, wave 3).
foreach(_dep vi_capture vi_telemetry vi_procctl vi_runtime)
  if(NOT TARGET ${_dep})
    message(WARNING "vi_tune needs ${_dep} (VI_BUILD_CAPTURE / TELEMETRY / PROCCTL / RUNTIME = ON); component skipped")
    return()
  endif()
endforeach()

add_library(vi_tune STATIC
  adapter.cpp
  gates.cpp
  inproc_frames.cpp
  json_pointer.cpp
  learn.cpp
  manifest.cpp
  orchestrator.cpp
  planner.cpp
  real_backends.cpp
  report.cpp
  scoring.cpp
  settings_txn.cpp
  stats.cpp
  sweep.cpp
  xml_editor.cpp)
target_include_directories(vi_tune PUBLIC include)
# version: GetFileVersionInfoW / VerQueryValueW (learn mode records the game's file version). Import library of an OS
# component only.
target_link_libraries(vi_tune PUBLIC vi_capture vi_telemetry vi_procctl vi_runtime vi_core PRIVATE version)
