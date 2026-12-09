# vi_runtime unit tests. Assert correctness only (never performance): the machine may be heavily loaded.
vi_add_test(test_runtime_topology SOURCES test_topology.cpp LIBS vi_runtime LABELS unit runtime)
vi_add_test(test_runtime_cpuid SOURCES test_cpuid.cpp LIBS vi_runtime LABELS unit runtime)
vi_add_test(test_runtime_thread_policy SOURCES test_thread_policy.cpp LIBS vi_runtime LABELS unit runtime)
vi_add_test(test_runtime_job_system SOURCES test_job_system.cpp LIBS vi_runtime LABELS unit runtime)
# seh_helpers.cpp isolates __try/__except (structured exception handling) from C++ code with destructors.
vi_add_test(test_runtime_guest_memory SOURCES test_guest_memory.cpp seh_helpers.cpp LIBS vi_runtime LABELS unit runtime)
vi_add_test(test_runtime_cpu_bench SOURCES test_cpu_bench.cpp LIBS vi_runtime LABELS unit runtime)
vi_add_test(test_runtime_probe SOURCES test_probe.cpp LIBS vi_runtime LABELS unit runtime)
