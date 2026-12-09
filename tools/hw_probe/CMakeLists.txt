# hw_probe: one-shot machine probe (CPU topology/ISA, D3D12 caps, gpu_ext platform extensions) that writes
# the raw JSON behind config/hardware_profile.json. Build lines moved verbatim from tools/CMakeLists.txt in
# Phase 1 wave 0 (only the source path is now relative to this directory); tools/CMakeLists.txt keeps the
# guarding condition and is frozen after wave 0, so later hw_probe work edits only this file.
add_executable(hw_probe main.cpp)
target_link_libraries(hw_probe PRIVATE vi_runtime vi_gpu vi_gpu_ext vi::agility_sdk)
vi_gpu_ext_deploy(hw_probe)   # = vi_copy_runtime_dlls + XeSS DLLs the shared glob misses
