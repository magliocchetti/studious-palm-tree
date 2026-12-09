# vi_runtime: hybrid-topology-aware native runtime services (topology, CPUID, thread policy, job system,
# guest address space, CPU micro-benchmarks, machine probe). Windows 11 x64 / MSVC only.
add_library(vi_runtime STATIC
  topology.cpp
  cpuid.cpp
  thread_policy.cpp
  job_system.cpp
  guest_memory.cpp
  cpu_bench.cpp
  probe.cpp)
target_include_directories(vi_runtime PUBLIC include)
target_link_libraries(vi_runtime
  PUBLIC vi_core
  # avrt: MMCSS (AvSetMmThreadCharacteristicsW); powrprof: active scheme / effective power mode;
  # synchronization: WaitOnAddress/WakeByAddress*; advapi32: token privilege inspection.
  PRIVATE avrt powrprof synchronization advapi32)
# VirtualAlloc2 / MapViewOfFile3 / UnmapViewOfFile2 are exported by kernelbase.dll but only appear in the
# OneCore umbrella import library, which would shadow kernel32.lib for the whole link. They are resolved at
# runtime with GetProcAddress (types taken from the SDK declarations via decltype) instead.

# Stand-alone CPU/topology probe: prints probe_cpu() JSON (optionally with the bounded benchmark suite).
add_executable(vi_runtime_probe tools/runtime_probe_main.cpp)
target_link_libraries(vi_runtime_probe PRIVATE vi_runtime)
