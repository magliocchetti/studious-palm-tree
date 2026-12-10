# vi_telemetry unit tests (label: telemetry). Correctness only: no test asserts timing or a performance number.
# The live tests sample briefly and check only physically certain properties (monotonic counters, sign
# conventions, structure); they skip (exit 77) only when the device or driver they need does not exist.
if(NOT TARGET vi_telemetry)
  return()
endif()

foreach(t emi_parse summarize battery_sign flags_tristate)
  vi_add_test(test_telemetry_${t} SOURCES test_${t}.cpp LIBS vi_telemetry LABELS unit telemetry TIMEOUT 120)
endforeach()
# Also runs the parsers over the REAL instance names of this machine's PDH counter sets (read-only, unelevated).
vi_add_test(test_telemetry_pdh_parse SOURCES test_pdh_parse.cpp LIBS vi_telemetry pdh LABELS unit telemetry live
            TIMEOUT 120)

# Writes a log file: always into the build tree (never the real per-user data directory).
vi_add_test(test_telemetry_jsonl_roundtrip SOURCES test_jsonl_roundtrip.cpp LIBS vi_telemetry LABELS unit telemetry
            TIMEOUT 120 ENVIRONMENT "VI_NATIVE_DATA_DIR=${CMAKE_CURRENT_BINARY_DIR}/test_data/jsonl_roundtrip")

# Live sources: serial so concurrent tests do not share the EMI / IGCL devices.
vi_add_test(test_telemetry_emi_live SOURCES test_emi_live.cpp LIBS vi_telemetry LABELS unit telemetry live
            RUN_SERIAL TIMEOUT 180)
vi_add_test(test_telemetry_environment SOURCES test_environment.cpp LIBS vi_telemetry LABELS unit telemetry live
            RUN_SERIAL TIMEOUT 180)
# Uses the private Authenticode helper (src/telemetry/internal.h) to prove an unsigned PE is refused.
vi_add_test(test_telemetry_igcl_live SOURCES test_igcl_live.cpp LIBS vi_telemetry LABELS unit telemetry live
            RUN_SERIAL TIMEOUT 180 INCLUDES ${PROJECT_SOURCE_DIR}/src/telemetry)
