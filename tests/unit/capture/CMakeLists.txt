# vi_capture tests (docs/PHASE1_DESIGN.md "capture" (6)). Correctness only, never timing.
# MUST-RUN (config/must_run.json W1): test_capture_gold_etl, test_capture_privilege, test_capture_shims,
# test_capture_stale_sessions; test_capture_live after OA-4 (exit 77 while live capture is not permitted).
if(NOT TARGET vi_capture)
  return()
endif()

# Gold ETLs + CSVs of the promoted PresentMon (Tests/Gold, byte-identical between v2.6.1 and dev).
set(_gold_defs VI_CAPTURE_TEST_HAVE_PM=0)
if(VI_CAPTURE_HAVE_PM)
  set(_gold_defs VI_CAPTURE_TEST_HAVE_PM=1 "VI_PM_GOLD_DIR=\"${VI_CAPTURE_PM_ROOT}/Tests/Gold\"")
endif()
vi_add_test(test_capture_gold_etl SOURCES test_gold_etl.cpp LIBS vi_capture LABELS unit capture TIMEOUT 600
            DEFINITIONS ${_gold_defs})

vi_add_test(test_capture_privilege SOURCES test_privilege.cpp LIBS vi_capture LABELS unit capture)

# The shims are ours: compiled here against the source copies (no PresentMon needed).
vi_add_test(test_capture_shims SOURCES test_shims.cpp LIBS vi_capture LABELS unit capture
            INCLUDES ${VI_CAPTURE_SHIM_DIR})

vi_add_test(test_capture_stale_sessions SOURCES test_stale_sessions.cpp LIBS vi_capture LABELS unit capture)

# CSV / windows / summary / drain criterion / start() validation over synthetic records (no ETW, no PresentMon).
# Not in config/must_run.json (the design lists 5 capture tests); it runs in every build.
vi_add_test(test_capture_frames SOURCES test_frames.cpp LIBS vi_capture LABELS unit capture
            INCLUDES ${PROJECT_SOURCE_DIR}/src/capture)

# Live real-time capture of a flip-model swap chain in this process. Exits 77 unless the token may start a
# real-time ETW session (Performance Log Users or elevated: owner action OA-4).
vi_add_test(test_capture_live SOURCES test_live.cpp LIBS vi_capture d3d11 dxgi LABELS unit capture privileged
            RUN_SERIAL TIMEOUT 300)
