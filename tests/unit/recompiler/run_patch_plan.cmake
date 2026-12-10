# recomp_cli_patch_plan: runs `vi_recomp patch-plan` on guest_dll, then validates the JSON it wrote with
# recomp_json_check (an independent reader built on vi::json::parse). Fails (non-zero exit) on any error.
#   1) default policy;
#   2) --policy file: a red-zone guest with an explicit CPUID profile ("0x.." register strings) must plan and emit
#      too, and the report must echo the policy;
#   3) an invalid policy file is rejected with its diagnostic (exit 1, no output file).
foreach(v CLI CHECK IMAGE OUT HOST)
  if(NOT DEFINED ${v})
    message(FATAL_ERROR "run_patch_plan.cmake: -D${v}=... is required")
  endif()
endforeach()
get_filename_component(dir "${OUT}" DIRECTORY)
set(policy "${dir}/patch_policy.json")
set(out2 "${dir}/patch_plan_policy.json")
set(bad_policy "${dir}/patch_policy_bad.json")
set(out3 "${dir}/patch_plan_bad.json")

# ---- 1) default policy ----
file(REMOVE "${OUT}")
execute_process(COMMAND "${CLI}" patch-plan "${IMAGE}" --host-features "${HOST}" --out "${OUT}"
                RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "vi_recomp patch-plan exited with ${rc}")
endif()
if(NOT EXISTS "${OUT}")
  message(FATAL_ERROR "vi_recomp patch-plan wrote no output file")
endif()
execute_process(COMMAND "${CHECK}" "${OUT}" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "recomp_json_check rejected the patch plan (exit ${rc})")
endif()

# ---- 2) --policy ----
# EBX/EDX/ECX = "Auth" "enti" "cAMD" (AMD APM Vol. 3, CPUID Fn0000_0000).
file(WRITE "${policy}" "{\"guest_has_red_zone\": true, \"rebase_tsc\": false, \"cpuid_profile\": [{\"leaf\": 0, "
                       "\"eax\": 1, \"ebx\": \"0x68747541\", \"edx\": \"0x69746E65\", \"ecx\": \"0x444D4163\"}]}\n")
file(REMOVE "${out2}")
execute_process(COMMAND "${CLI}" patch-plan "${IMAGE}" --policy "${policy}" --host-features "${HOST}" --out "${out2}"
                RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "vi_recomp patch-plan --policy exited with ${rc}")
endif()
execute_process(COMMAND "${CHECK}" "${out2}" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "recomp_json_check rejected the --policy patch plan (exit ${rc})")
endif()
file(READ "${out2}" txt)
string(JSON rz GET "${txt}" policy guest_has_red_zone)
string(JSON prz GET "${txt}" plan guest_has_red_zone)
string(JSON tsc GET "${txt}" policy rebase_tsc)
string(JSON ncpuid GET "${txt}" policy cpuid_profile_entries)
if(NOT rz STREQUAL "ON" OR NOT prz STREQUAL "ON" OR NOT tsc STREQUAL "OFF" OR NOT ncpuid EQUAL 1)
  message(FATAL_ERROR "the --policy report does not reflect the policy (red zone ${rz}/${prz}, rebase_tsc ${tsc}, "
                      "cpuid entries ${ncpuid})")
endif()

# ---- 3) invalid policy ----
file(WRITE "${bad_policy}" "{\"no_such_key\": true}\n")
file(REMOVE "${out3}")
execute_process(COMMAND "${CLI}" patch-plan "${IMAGE}" --policy "${bad_policy}" --host-features "${HOST}"
                        --out "${out3}"
                RESULT_VARIABLE rc OUTPUT_VARIABLE so ERROR_VARIABLE se)
if(NOT rc EQUAL 1 OR NOT "${so}${se}" MATCHES "ERROR +policy: unknown policy key 'no_such_key'" OR EXISTS "${out3}")
  message(FATAL_ERROR "an invalid policy was not rejected as expected (exit ${rc}): ${so}${se}")
endif()
message(STATUS "recomp_cli_patch_plan: default policy, --policy and invalid-policy runs OK")
