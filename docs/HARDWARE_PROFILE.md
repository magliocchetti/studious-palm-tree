# HARDWARE PROFILE — Lenovo Yoga Slim 7i 14ILL10 (Core Ultra 7 258V / Arc 140V)

Generated from `config/hardware_profile.json` (schema `studious-palm-tree/hardware_profile/1`, probe run 2026-12-09T04:18:58Z, benchmarks on).
All values are measured on this machine unless the key name says `theoretical`. Regenerate:
`build/release/bin/hw_probe.exe && .venv/Scripts/python.exe -I tools/hw_probe/host_inventory.py && .venv/Scripts/python.exe -I tools/hw_probe/render_profile.py`

## Key facts

| Fact | Value |
|---|---|
| CPU | Intel(R) Core(TM) Ultra 7 258V |
| CPUID signature | 0xb06d1 |
| Hybrid CPU | yes |
| Logical processors | 8 |
| OS-enabled AVX state | yes |
| OS AVX-512 state enabled | no |
| Physical memory (bytes) | 33873780736 |
| Memory load during probe (%) | 95 |
| Effective power mode | max_performance |
| Power-mode overlay (AC / DC) | {"ac":"ded574b5-45a0-4f42-8737-46345c09c238","dc":"961cc777-2547-4f9d-8174-7d86181b8a7a","on_ac":true,"ac_mode":"best_performance","dc_mode":"best_power_effi... |
| GPU | Intel(R) Arc(TM) 140V GPU (16GB) |
| GPU driver (UMD) | 32.0.101.8860 |
| D3D12Core in use | 1.621.0.0 |
| Agility runtime exe-local | yes |
| Max feature level | 12_2 |
| Highest shader model (verified by execution) | 6.10 |
| UMA | yes |
| Cache-coherent UMA | no |
| UMA allocator strategy | gpu_upload_heap |
| Measured FP32 TFLOPS (best) | 2.542 |
| Measured FP32 TFLOPS median | 2.404 |
| GPU compute copy GB/s (best, copied bytes) | 47.08 |
| GPU compute copy traffic GB/s (read+write) | 94.17 |
| Copy engine GB/s (best) | 37.01 |
| XeSS available | yes |
| DirectStorage available | yes |
| NPU found (DXCore) | yes |
| Tearing (VRR) supported | yes |
| OS | Microsoft Windows 11 Enterprise Insider Preview |
| OS build | 26340 |
| BIOS | QSCN33WW |

## Full measured profile

## cpu


### cpu.topology

| Key | Value |
|---|---|
| `logical_processors` | 8 |
| `physical_cores` | 8 |
| `hybrid` | yes |

#### cpu.topology.classes (2 entries)

| name | efficiency_class | physical_cores | logical_processors | l2_bytes_per_instance | llc_level | llc_bytes |
|---|---|---|---|---|---|---|
| performance | 1 | 4 | 4 | 2621440 | 3 | 12582912 |
| efficiency | 0 | 4 | 4 | 4194304 | 2 | 4194304 |

#### cpu.topology.cpu_sets (8 entries)

| id | group | logical_processor_index | core_index | last_level_cache_index | numa_node_index | efficiency_class | scheduling_class | parked | allocated |
|---|---|---|---|---|---|---|---|---|---|
| 256 | 0 | 0 | 0 | 0 | 0 | 1 | 1 | no | no |
| 257 | 0 | 1 | 1 | 0 | 0 | 1 | 2 | no | no |
| 258 | 0 | 2 | 2 | 0 | 0 | 1 | 1 | no | no |
| 259 | 0 | 3 | 3 | 0 | 0 | 1 | 2 | no | no |
| 260 | 0 | 4 | 4 | 4 | 0 | 0 | 0 | no | no |
| 261 | 0 | 5 | 5 | 4 | 0 | 0 | 0 | no | no |
| 262 | 0 | 6 | 6 | 4 | 0 | 0 | 0 | no | no |
| 263 | 0 | 7 | 7 | 4 | 0 | 0 | 0 | no | no |

#### cpu.topology.cores (8 entries)

| efficiency_class | smt | relative_performance | relative_efficiency | logical_count |
|---|---|---|---|---|
| 1 | no | 0 | 0 | 1 |
| 1 | no | 0 | 0 | 1 |
| 1 | no | 0 | 0 | 1 |
| 1 | no | 0 | 0 | 1 |
| 0 | no | 0 | 0 | 1 |
| 0 | no | 0 | 0 | 1 |
| 0 | no | 0 | 0 | 1 |
| 0 | no | 0 | 0 | 1 |

#### cpu.topology.caches (22 entries)

| level | type | size_bytes | associativity | line_size | logical_count |
|---|---|---|---|---|---|
| 1 | data | 49152 | 12 | 64 | 1 |
| 1 | instruction | 65536 | 16 | 64 | 1 |
| 2 | unified | 2621440 | 10 | 64 | 1 |
| 3 | unified | 12582912 | 12 | 64 | 4 |
| 1 | data | 49152 | 12 | 64 | 1 |
| 1 | instruction | 65536 | 16 | 64 | 1 |
| 2 | unified | 2621440 | 10 | 64 | 1 |
| 1 | data | 49152 | 12 | 64 | 1 |
| 1 | instruction | 65536 | 16 | 64 | 1 |
| 2 | unified | 2621440 | 10 | 64 | 1 |
| 1 | data | 49152 | 12 | 64 | 1 |
| 1 | instruction | 65536 | 16 | 64 | 1 |
| 2 | unified | 2621440 | 10 | 64 | 1 |
| 1 | data | 32768 | 8 | 64 | 1 |
| 1 | instruction | 65536 | 8 | 64 | 1 |
| 2 | unified | 4194304 | 16 | 64 | 4 |
| 1 | data | 32768 | 8 | 64 | 1 |
| 1 | instruction | 65536 | 8 | 64 | 1 |
| 1 | data | 32768 | 8 | 64 | 1 |
| 1 | instruction | 65536 | 8 | 64 | 1 |
| 1 | data | 32768 | 8 | 64 | 1 |
| 1 | instruction | 65536 | 8 | 64 | 1 |

#### cpu.topology.numa_nodes (1 entries)

| node |
|---|
| 0 |

#### cpu.topology.packages (1 entries)


### cpu.cpuid

| Key | Value |
|---|---|
| `vendor` | GenuineIntel |
| `brand` | Intel(R) Core(TM) Ultra 7 258V |
| `max_basic_leaf` | 0x23 |
| `max_extended_leaf` | 0x80000008 |
| `signature` | 0xb06d1 |
| `family` | 6 |
| `model` | 189 |
| `model_hex` | 0xbd |
| `stepping` | 1 |
| `base_family` | 6 |
| `base_model` | 13 |
| `extended_family` | 0 |
| `extended_model` | 11 |
| `hybrid` | yes |
| `osxsave` | yes |
| `xcr0` | 0x7 |
| `os_avx` | yes |
| `os_avx512` | no |
| `os_amx` | no |

#### cpu.cpuid.features (59 entries)

SSE, SSE2, SSE3, PCLMULQDQ, SSSE3, FMA, CMPXCHG16B, SSE4.1, SSE4.2, MOVBE, POPCNT, AES, XSAVE, OSXSAVE, AVX, F16C, RDRAND, FSGSBASE, BMI1, AVX2, BMI2, ERMS, RDSEED, ADX, CLFLUSHOPT, CLWB, SHA, WAITPKG, GFNI, VAES, VPCLMULQDQ, RDPID, MOVDIRI, MOVDIR64B, FSRM, SERIALIZE, HYBRID, SHA512, SM3, SM4, AVX_VNNI, CMPCCXADD, FSRS, AVX_IFMA, AVX_VNNI_INT8, AVX_NE_CONVERT, AVX_VNNI_INT16, XSAVEOPT, XSAVEC, XSAVES, LAHF_SAHF, LZCNT, ABM, PREFETCHW, NX, PAGE1GB, RDTSCP, LM, INVARIANT_TSC

#### cpu.cpuid.cpuid_only_features (0 entries)



#### cpu.cpuid.raw


##### cpu.cpuid.raw.leaf_01

| Key | Value |
|---|---|
| `eax` | 0xb06d1 |
| `ebx` | 0x40800800 |
| `ecx` | 0xfffaf38b |
| `edx` | 0xbfcbfbff |

##### cpu.cpuid.raw.leaf_07_0

| Key | Value |
|---|---|
| `eax` | 0x2 |
| `ebx` | 0x239ca7a9 |
| `ecx` | 0x184007a4 |
| `edx` | 0xbc1cc410 |

##### cpu.cpuid.raw.leaf_07_1

| Key | Value |
|---|---|
| `eax` | 0xc00997 |
| `ebx` | 0x2 |
| `ecx` | 0x0 |
| `edx` | 0x430 |

##### cpu.cpuid.raw.leaf_80000001

| Key | Value |
|---|---|
| `eax` | 0x0 |
| `ebx` | 0x0 |
| `ecx` | 0x121 |
| `edx` | 0x2c100800 |

#### cpu.cpuid.core_types (8 entries)

| cpu_set_id | group | logical_processor_index | efficiency_class | measured | core_type | core_type_raw | native_model_id |
|---|---|---|---|---|---|---|---|
| 256 | 0 | 0 | 1 | yes | core | 0x40 | 0x3 |
| 257 | 0 | 1 | 1 | yes | core | 0x40 | 0x3 |
| 258 | 0 | 2 | 1 | yes | core | 0x40 | 0x3 |
| 259 | 0 | 3 | 1 | yes | core | 0x40 | 0x3 |
| 260 | 0 | 4 | 0 | yes | atom | 0x20 | 0x3 |
| 261 | 0 | 5 | 0 | yes | atom | 0x20 | 0x3 |
| 262 | 0 | 6 | 0 | yes | atom | 0x20 | 0x3 |
| 263 | 0 | 7 | 0 | yes | atom | 0x20 | 0x3 |

### cpu.memory

| Key | Value |
|---|---|
| `memory_load_percent` | 95 |
| `total_phys` | 33873780736 |
| `avail_phys` | 1679003648 |
| `total_page_file` | 76552056832 |
| `avail_page_file` | 10566909952 |
| `total_virtual` | 140737488224256 |
| `avail_virtual` | 140733097377792 |
| `installed_bytes` | 34359738368 |
| `page_size` | 4096 |
| `allocation_granularity` | 65536 |
| `user_address_min` | 0x10000 |
| `user_address_max` | 0x7ffffffeffff |

#### cpu.memory.large_pages

| Key | Value |
|---|---|
| `large_page_minimum` | 2097152 |
| `lock_memory_privilege_present` | no |
| `lock_memory_privilege_enabled` | no |
| `usable` | no |

### cpu.power

| Key | Value |
|---|---|
| `ac_line_status` | online |
| `battery_flag` | 1 |
| `battery_present` | yes |
| `battery_percent` | 79 |
| `battery_saver_on` | no |
| `active_scheme_guid` | 381b4222-f694-41f0-9685-ff5bb260df2e |
| `active_scheme_name` | Balanced |
| `effective_power_mode` | max_performance |
| `effective_power_mode_raw` | 4 |

### cpu.bench

| Key | Value |
|---|---|
| `elapsed_s` | 6.518 |
| `budget_exhausted` | no |

#### cpu.bench.method

| Key | Value |
|---|---|
| `latency` | random single-cycle pointer chase over 64B lines, 4KiB pages (includes TLB misses), median ns/load |
| `int_add` | JIT chain of dependent 64-bit adds, adds per ns (~effective GHz), median |
| `fma` | AVX2 FP32 FMA, 12 independent ymm accumulators, single thread, median GFLOPS |
| `bandwidth` | AVX2 temporal loads/stores, hard-pinned threads, median GB/s (copy = read+write bytes) |
| `pingpong` | shared cache line, one-way = round trip / 2, median ns |

#### cpu.bench.classes (2 entries)

| class | efficiency_class | cpu_set_id | pinned | int_add_per_ns | int_add_verified | fma_gflops |
|---|---|---|---|---|---|---|
| performance | 1 | 256 | yes | 1.368 | yes | 46.97 |
| efficiency | 0 | 260 | yes | 2.275 | yes | 83.62 |

#### cpu.bench.bandwidth (4 entries)

| label | threads | read_gbps | write_gbps | copy_gbps |
|---|---|---|---|---|
| 1xP | 1 | 13.67 | 9.935 | 11.29 |
| allP | 4 | 30.47 | 19.93 | 30.94 |
| allE | 4 | 32.5 | 23.93 | 26.37 |
| all | 8 | 57.17 | 35.79 | 48.99 |

#### cpu.bench.pingpong (3 entries)

| pair | cpu_set_a | cpu_set_b | one_way_ns |
|---|---|---|---|
| P<->P | 256 | 257 | 118.1 |
| P<->E | 256 | 260 | 190.2 |
| E<->E | 260 | 261 | 49.68 |

#### cpu.bench.notes (0 entries)



## gpu

| Key | Value |
|---|---|
| `ok` | yes |
| `device_feature_level` | 12_2 |
| `validation_errors` | 0 |
| `device_removed_reason` | 0x00000000 The operation completed successfully. |

### gpu.runtime

| Key | Value |
|---|---|
| `d3d12core_loaded` | yes |
| `d3d12core_path` | <repo>\build\release\bin\D3D12\D3D12Core.dll |
| `d3d12core_file_version` | 1.621.0.0 |
| `agility_exe_local_loaded` | yes |
| `exe_local_d3d12core_path` | <repo>\build\release\bin\D3D12\D3D12Core.dll |
| `exe_local_d3d12core_present` | yes |
| `exe_local_d3d12core_file_version` | 1.621.0.0 |
| `exe_exports_found` | yes |
| `exe_D3D12SDKVersion` | 621 |
| `exe_D3D12SDKPath` | .\D3D12\ |
| `header_D3D12_SDK_VERSION` | 621 |
| `device_configuration_available` | yes |
| `device_configuration_sdk_version` | 621 |
| `sdk_layers_path` |  |
| `debug_layer_requested` | no |
| `debug_layer` | no |
| `gpu_based_validation` | no |
| `dxgi_debug_factory` | no |
| `info_queue_callback` | no |

### gpu.adapter

| Key | Value |
|---|---|
| `name` | Intel(R) Arc(TM) 140V GPU (16GB) |
| `vendor_id` | 0x8086 |
| `device_id` | 0x64A0 |
| `subsys_id` | 0x383E17AA |
| `revision` | 4 |
| `dedicated_video_memory_bytes` | 134217728 |
| `dedicated_system_memory_bytes` | 0 |
| `shared_system_memory_bytes` | 29470189240 |
| `software` | no |
| `umd_version` | 32.0.101.8860 |

### gpu.caps

| Key | Value |
|---|---|
| `max_feature_level` | 12_2 |
| `highest_shader_model` | 6.10 |
| `header_highest_shader_model` | 6.10 |
| `root_signature` | 1.2 |

#### gpu.caps.adapter

| Key | Value |
|---|---|
| `name` | Intel(R) Arc(TM) 140V GPU (16GB) |
| `vendor_id` | 0x8086 |
| `device_id` | 0x64A0 |
| `subsys_id` | 0x383E17AA |
| `revision` | 4 |
| `dedicated_video_memory_bytes` | 134217728 |
| `dedicated_system_memory_bytes` | 0 |
| `shared_system_memory_bytes` | 29470189240 |
| `software` | no |
| `umd_version` | 32.0.101.8860 |

#### gpu.caps.driver

| Key | Value |
|---|---|
| `umd_version` | 32.0.101.8860 |
| `query` | IDXGIAdapter::CheckInterfaceSupport(__uuidof(IDXGIDevice)) |

#### gpu.caps.video_memory


##### gpu.caps.video_memory.local

| Key | Value |
|---|---|
| `budget_bytes` | 28664882872 |
| `current_usage_bytes` | 577536 |
| `available_for_reservation_bytes` | 14466659164 |
| `current_reservation_bytes` | 0 |

##### gpu.caps.video_memory.non_local

| Key | Value |
|---|---|
| `budget_bytes` | 0 |
| `current_usage_bytes` | 0 |
| `available_for_reservation_bytes` | 0 |
| `current_reservation_bytes` | 0 |

#### gpu.caps.architecture1

| Key | Value |
|---|---|
| `supported` | yes |
| `NodeIndex` | 0 |
| `TileBasedRenderer` | no |
| `UMA` | yes |
| `CacheCoherentUMA` | no |
| `IsolatedMMU` | yes |

#### gpu.caps.options


##### gpu.caps.options.D3D12_OPTIONS

| Key | Value |
|---|---|
| `supported` | yes |
| `DoublePrecisionFloatShaderOps` | yes |
| `OutputMergerLogicOp` | yes |
| `TiledResourcesTier` | D3D12_TILED_RESOURCES_TIER_4 |
| `ResourceBindingTier` | D3D12_RESOURCE_BINDING_TIER_3 |
| `PSSpecifiedStencilRefSupported` | yes |
| `TypedUAVLoadAdditionalFormats` | yes |
| `ROVsSupported` | yes |
| `ConservativeRasterizationTier` | D3D12_CONSERVATIVE_RASTERIZATION_TIER_3 |
| `MaxGPUVirtualAddressBitsPerResource` | 44 |
| `StandardSwizzle64KBSupported` | no |
| `CrossNodeSharingTier` | D3D12_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED |
| `CrossAdapterRowMajorTextureSupported` | yes |
| `VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation` | yes |
| `ResourceHeapTier` | D3D12_RESOURCE_HEAP_TIER_2 |

###### gpu.caps.options.D3D12_OPTIONS.MinPrecisionSupport

| Key | Value |
|---|---|
| `raw` | 2 |

###### gpu.caps.options.D3D12_OPTIONS.MinPrecisionSupport.flags (1 entries)

D3D12_SHADER_MIN_PRECISION_SUPPORT_16_BIT

##### gpu.caps.options.D3D12_OPTIONS1

| Key | Value |
|---|---|
| `supported` | yes |
| `WaveOps` | yes |
| `WaveLaneCountMin` | 16 |
| `WaveLaneCountMax` | 32 |
| `TotalLaneCount` | 2048 |
| `ExpandedComputeResourceStates` | yes |
| `Int64ShaderOps` | yes |

##### gpu.caps.options.D3D12_OPTIONS2

| Key | Value |
|---|---|
| `supported` | yes |
| `DepthBoundsTestSupported` | yes |
| `ProgrammableSamplePositionsTier` | D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_1 |

##### gpu.caps.options.D3D12_OPTIONS3

| Key | Value |
|---|---|
| `supported` | yes |
| `CopyQueueTimestampQueriesSupported` | yes |
| `CastingFullyTypedFormatSupported` | yes |
| `ViewInstancingTier` | D3D12_VIEW_INSTANCING_TIER_2 |
| `BarycentricsSupported` | yes |

###### gpu.caps.options.D3D12_OPTIONS3.WriteBufferImmediateSupportFlags

| Key | Value |
|---|---|
| `raw` | 15 |

###### gpu.caps.options.D3D12_OPTIONS3.WriteBufferImmediateSupportFlags.flags (4 entries)

D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT, D3D12_COMMAND_LIST_SUPPORT_FLAG_BUNDLE, D3D12_COMMAND_LIST_SUPPORT_FLAG_COMPUTE, D3D12_COMMAND_LIST_SUPPORT_FLAG_COPY

##### gpu.caps.options.D3D12_OPTIONS4

| Key | Value |
|---|---|
| `supported` | yes |
| `MSAA64KBAlignedTextureSupported` | yes |
| `SharedResourceCompatibilityTier` | D3D12_SHARED_RESOURCE_COMPATIBILITY_TIER_2 |
| `Native16BitShaderOpsSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS5

| Key | Value |
|---|---|
| `supported` | yes |
| `SRVOnlyTiledResourceTier3` | yes |
| `RenderPassesTier` | D3D12_RENDER_PASS_TIER_2 |
| `RaytracingTier` | D3D12_RAYTRACING_TIER_1_1 |

##### gpu.caps.options.D3D12_OPTIONS6

| Key | Value |
|---|---|
| `supported` | yes |
| `AdditionalShadingRatesSupported` | yes |
| `PerPrimitiveShadingRateSupportedWithViewportIndexing` | yes |
| `VariableShadingRateTier` | D3D12_VARIABLE_SHADING_RATE_TIER_2 |
| `ShadingRateImageTileSize` | 8 |
| `BackgroundProcessingSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS7

| Key | Value |
|---|---|
| `supported` | yes |
| `MeshShaderTier` | D3D12_MESH_SHADER_TIER_1 |
| `SamplerFeedbackTier` | D3D12_SAMPLER_FEEDBACK_TIER_1_0 |

##### gpu.caps.options.D3D12_OPTIONS8

| Key | Value |
|---|---|
| `supported` | yes |
| `UnalignedBlockTexturesSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS9

| Key | Value |
|---|---|
| `supported` | yes |
| `MeshShaderPipelineStatsSupported` | yes |
| `MeshShaderSupportsFullRangeRenderTargetArrayIndex` | yes |
| `AtomicInt64OnTypedResourceSupported` | yes |
| `AtomicInt64OnGroupSharedSupported` | no |
| `DerivativesInMeshAndAmplificationShadersSupported` | no |
| `WaveMMATier` | D3D12_WAVE_MMA_TIER_NOT_SUPPORTED |

##### gpu.caps.options.D3D12_OPTIONS10

| Key | Value |
|---|---|
| `supported` | yes |
| `VariableRateShadingSumCombinerSupported` | no |
| `MeshShaderPerPrimitiveShadingRateSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS11

| Key | Value |
|---|---|
| `supported` | yes |
| `AtomicInt64OnDescriptorHeapResourceSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS12

| Key | Value |
|---|---|
| `supported` | yes |
| `MSPrimitivesPipelineStatisticIncludesCulledPrimitives` | D3D12_TRI_STATE_TRUE |
| `EnhancedBarriersSupported` | yes |
| `RelaxedFormatCastingSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS13

| Key | Value |
|---|---|
| `supported` | yes |
| `UnrestrictedBufferTextureCopyPitchSupported` | yes |
| `UnrestrictedVertexElementAlignmentSupported` | yes |
| `InvertedViewportHeightFlipsYSupported` | yes |
| `InvertedViewportDepthFlipsZSupported` | yes |
| `TextureCopyBetweenDimensionsSupported` | yes |
| `AlphaBlendFactorSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS14

| Key | Value |
|---|---|
| `supported` | yes |
| `AdvancedTextureOpsSupported` | yes |
| `WriteableMSAATexturesSupported` | no |
| `IndependentFrontAndBackStencilRefMaskSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS15

| Key | Value |
|---|---|
| `supported` | yes |
| `TriangleFanSupported` | yes |
| `DynamicIndexBufferStripCutSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS16

| Key | Value |
|---|---|
| `supported` | yes |
| `DynamicDepthBiasSupported` | yes |
| `GPUUploadHeapSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS17

| Key | Value |
|---|---|
| `supported` | yes |
| `NonNormalizedCoordinateSamplersSupported` | yes |
| `ManualWriteTrackingResourceSupported` | no |

##### gpu.caps.options.D3D12_OPTIONS18

| Key | Value |
|---|---|
| `supported` | yes |
| `RenderPassesValid` | yes |

##### gpu.caps.options.D3D12_OPTIONS19

| Key | Value |
|---|---|
| `supported` | yes |
| `MismatchingOutputDimensionsSupported` | yes |
| `SupportedSampleCountsWithNoOutputs` | 31 |
| `PointSamplingAddressesNeverRoundUp` | yes |
| `RasterizerDesc2Supported` | yes |
| `NarrowQuadrilateralLinesSupported` | yes |
| `AnisoFilterWithPointMipSupported` | yes |
| `MaxSamplerDescriptorHeapSize` | 4000 |
| `MaxSamplerDescriptorHeapSizeWithStaticSamplers` | 2048 |
| `MaxViewDescriptorHeapSize` | 1000000 |
| `ComputeOnlyCustomHeapSupported` | no |

##### gpu.caps.options.D3D12_OPTIONS20

| Key | Value |
|---|---|
| `supported` | yes |
| `ComputeOnlyWriteWatchSupported` | yes |
| `RecreateAtTier` | D3D12_RECREATE_AT_TIER_1 |

##### gpu.caps.options.D3D12_OPTIONS21

| Key | Value |
|---|---|
| `supported` | yes |
| `WorkGraphsTier` | D3D12_WORK_GRAPHS_TIER_1_0 |
| `ExecuteIndirectTier` | D3D12_EXECUTE_INDIRECT_TIER_1_0 |
| `SampleCmpGradientAndBiasSupported` | no |
| `ExtendedCommandInfoSupported` | yes |

##### gpu.caps.options.D3D12_OPTIONS22

| Key | Value |
|---|---|
| `supported` | yes |
| `ShaderExecutionReorderingActuallyReorders` | yes |
| `CreateByteOffsetViewsSupported` | yes |
| `Max1DDispatchSize` | 65535 |
| `Max1DDispatchMeshSize` | 65535 |

#### gpu.caps.features


##### gpu.caps.features.SHADER_CACHE

| Key | Value |
|---|---|
| `supported` | yes |

###### gpu.caps.features.SHADER_CACHE.SupportFlags

| Key | Value |
|---|---|
| `raw` | 111 |

###### gpu.caps.features.SHADER_CACHE.SupportFlags.flags (6 entries)

D3D12_SHADER_CACHE_SUPPORT_SINGLE_PSO, D3D12_SHADER_CACHE_SUPPORT_LIBRARY, D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_INPROC_CACHE, D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_DISK_CACHE, D3D12_SHADER_CACHE_SUPPORT_SHADER_CONTROL_CLEAR, D3D12_SHADER_CACHE_SUPPORT_SHADER_SESSION_DELETE

##### gpu.caps.features.GPU_VIRTUAL_ADDRESS_SUPPORT

| Key | Value |
|---|---|
| `supported` | yes |
| `MaxGPUVirtualAddressBitsPerResource` | 44 |
| `MaxGPUVirtualAddressBitsPerProcess` | 49 |

##### gpu.caps.features.SERIALIZATION

| Key | Value |
|---|---|
| `supported` | yes |
| `NodeIndex` | 0 |
| `HeapSerializationTier` | D3D12_HEAP_SERIALIZATION_TIER_0 |

##### gpu.caps.features.EXISTING_HEAPS

| Key | Value |
|---|---|
| `supported` | yes |
| `Supported` | yes |

##### gpu.caps.features.DISPLAYABLE

| Key | Value |
|---|---|
| `supported` | yes |
| `DisplayableTexture` | yes |
| `SharedResourceCompatibilityTier` | D3D12_SHARED_RESOURCE_COMPATIBILITY_TIER_2 |

##### gpu.caps.features.CROSS_NODE

| Key | Value |
|---|---|
| `supported` | yes |
| `SharingTier` | D3D12_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED |
| `AtomicShaderInstructions` | no |

##### gpu.caps.features.PREDICATION

| Key | Value |
|---|---|
| `supported` | no |
| `hresult` | 0x80070057 The parameter is incorrect. |

##### gpu.caps.features.HARDWARE_COPY

| Key | Value |
|---|---|
| `supported` | no |
| `hresult` | 0x80070057 The parameter is incorrect. |

##### gpu.caps.features.D3D12_TIGHT_ALIGNMENT

| Key | Value |
|---|---|
| `supported` | yes |
| `SupportTier` | D3D12_TIGHT_ALIGNMENT_TIER_1 |

##### gpu.caps.features.APPLICATION_SPECIFIC_DRIVER_STATE

| Key | Value |
|---|---|
| `supported` | yes |
| `Supported` | yes |

##### gpu.caps.features.BYTECODE_BYPASS_HASH_SUPPORTED

| Key | Value |
|---|---|
| `supported` | yes |
| `Supported` | yes |

##### gpu.caps.features.EXPLICIT_PSDBS

| Key | Value |
|---|---|
| `supported` | yes |
| `ExplicitPsdbsSupported` | yes |

##### gpu.caps.features.COMMAND_QUEUE_PRIORITY


###### gpu.caps.features.COMMAND_QUEUE_PRIORITY.direct_high

| Key | Value |
|---|---|
| `supported` | yes |
| `PriorityForTypeIsSupported` | yes |

###### gpu.caps.features.COMMAND_QUEUE_PRIORITY.direct_global_realtime

| Key | Value |
|---|---|
| `supported` | yes |
| `PriorityForTypeIsSupported` | yes |

###### gpu.caps.features.COMMAND_QUEUE_PRIORITY.compute_high

| Key | Value |
|---|---|
| `supported` | yes |
| `PriorityForTypeIsSupported` | yes |

###### gpu.caps.features.COMMAND_QUEUE_PRIORITY.compute_global_realtime

| Key | Value |
|---|---|
| `supported` | yes |
| `PriorityForTypeIsSupported` | yes |

#### gpu.caps.heap_properties


##### gpu.caps.heap_properties.DEFAULT

| Key | Value |
|---|---|
| `CPUPageProperty` | D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE |
| `MemoryPoolPreference` | D3D12_MEMORY_POOL_L0 |

##### gpu.caps.heap_properties.UPLOAD

| Key | Value |
|---|---|
| `CPUPageProperty` | D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE |
| `MemoryPoolPreference` | D3D12_MEMORY_POOL_L0 |

##### gpu.caps.heap_properties.READBACK

| Key | Value |
|---|---|
| `CPUPageProperty` | D3D12_CPU_PAGE_PROPERTY_WRITE_BACK |
| `MemoryPoolPreference` | D3D12_MEMORY_POOL_L0 |

#### gpu.caps.summary

| Key | Value |
|---|---|
| `uma` | yes |
| `cache_coherent_uma` | no |
| `gpu_upload_heap` | yes |
| `max_feature_level` | 12_2 |
| `highest_shader_model` | 6.10 |
| `root_signature` | 1.2 |
| `wave_lane_count_min` | 16 |
| `wave_lane_count_max` | 32 |
| `total_lane_count` | 2048 |
| `raytracing_tier` | D3D12_RAYTRACING_TIER_1_1 |
| `variable_shading_rate_tier` | D3D12_VARIABLE_SHADING_RATE_TIER_2 |
| `mesh_shader_tier` | D3D12_MESH_SHADER_TIER_1 |
| `sampler_feedback_tier` | D3D12_SAMPLER_FEEDBACK_TIER_1_0 |
| `enhanced_barriers` | yes |
| `work_graphs_tier` | D3D12_WORK_GRAPHS_TIER_1_0 |

### gpu.uma_strategy

| Key | Value |
|---|---|
| `strategy` | gpu_upload_heap |
| `reason` | D3D12_OPTIONS16.GPUUploadHeapSupported: CPU-written/GPU-read buffers live in D3D12_HEAP_TYPE_GPU_UPLOAD (CPU-visible, GPU-preferred pool); no staging copy |
| `uma` | yes |
| `cache_coherent_uma` | no |
| `gpu_upload_heap_supported` | yes |
| `cpu_write_heap_type` | 5 |
| `cpu_write_combined` | yes |
| `zero_copy` | yes |
| `cpu_access_rule` | write-only: never read CPU-write mappings (uncached WC); use readback heaps for CPU reads |

### gpu.shader_model_verification

| Key | Value |
|---|---|
| `reported_highest` | 6.10 |
| `highest_verified_by_execution` | 6.10 |

#### gpu.shader_model_verification.variants (4 entries)

| profile | result |
|---|---|
| cs_6_6 | executed_ok |
| cs_6_8 | executed_ok |
| cs_6_9 | executed_ok |
| cs_6_10 | executed_ok |

### gpu.pso_cache_selftest

| Key | Value |
|---|---|
| `key` | 870e131e6cc02f75 |
| `file_bytes` | 2416 |
| `library_supported` | yes |
| `first_open` | fresh |
| `first_hits` | 0 |
| `first_misses` | 1 |
| `saved` | yes |
| `second_open` | loaded |
| `second_hits` | 1 |
| `second_misses` | 0 |
| `ok` | yes |

### gpu.microbench

| Key | Value |
|---|---|
| `timestamp_frequency_hz` | 19200000 |
| `elapsed_s` | 1.582 |
| `time_budget_s` | 20 |
| `validation_errors` | 0 |

#### gpu.microbench.fp32_fma

| Key | Value |
|---|---|
| `threads` | 1048576 |
| `iterations_per_thread` | 256 |
| `flops_per_dispatch` | 6.872e+10 |
| `results_finite` | yes |
| `best_tflops` | 2.542 |
| `median_tflops` | 2.404 |

##### gpu.microbench.fp32_fma.samples_tflops (5 entries)

0.7474, 1.553, 2.404, 2.458, 2.542

#### gpu.microbench.copy_compute

| Key | Value |
|---|---|
| `bytes` | 268435456 |
| `note` | GBps = bytes copied / s (1e9); traffic_GBps counts read + write |
| `verified` | yes |
| `best_GBps` | 47.08 |
| `median_GBps` | 46.31 |
| `best_traffic_GBps` | 94.17 |

##### gpu.microbench.copy_compute.samples_GBps (8 entries)

46.65, 46.58, 47.08, 46.94, 45.93, 46.05, 45.93, 35.24

#### gpu.microbench.copy_engine

| Key | Value |
|---|---|
| `bytes` | 268435456 |
| `note` | ID3D12GraphicsCommandList::CopyBufferRegion on the direct queue |
| `verified` | yes |
| `best_GBps` | 37.01 |
| `median_GBps` | 36.27 |
| `best_traffic_GBps` | 74.02 |

##### gpu.microbench.copy_engine.samples_GBps (8 entries)

36.42, 35.42, 36.05, 36.82, 36.11, 37.01, 36.69, 35.63

#### gpu.microbench.empty_dispatch

| Key | Value |
|---|---|
| `dispatches` | 2000 |
| `back_to_back_us_per_dispatch` | 0.882 |
| `serialized_us_per_dispatch` | 0.8818 |

#### gpu.microbench.reference

| Key | Value |
|---|---|
| `fp32_tflops_spec` | 3.99 |
| `fp32_basis` | Arc 140V spec: 8 Xe2 cores x 128 FP32 lanes x 2 FLOP/FMA x 1.95 GHz |
| `memory_GBps_spec` | 136.5 |
| `memory_basis` | LPDDR5X-8533, 128-bit bus, shared CPU/GPU/NPU |

## gpu_ext

| Key | Value |
|---|---|
| `schema` | vi.gpu_ext.probe/1 |
| `benchmarks` | yes |

### gpu_ext.d3d12

| Key | Value |
|---|---|
| `adapter` | Intel(R) Arc(TM) 140V GPU (16GB) |
| `vendor_id` | 0x8086 |
| `device_id` | 0x64A0 |
| `luid` | 00000000:0000FE9E |
| `dedicated_video_memory` | 134217728 |
| `shared_system_memory` | 29470189240 |
| `max_feature_level` | 12_2 |
| `d3d12core_path` | <repo>\build\release\bin\D3D12\D3D12Core.dll |
| `debug_layer` | no |

### gpu_ext.xess

| Key | Value |
|---|---|
| `available` | yes |
| `probe_seconds` | 11.25 |

#### gpu_ext.xess.sdk_dir_dlls (4 entries)

| present | path | size_bytes | file_version | product_version | name |
|---|---|---|---|---|---|
| yes | <repo>\build\release\bin\libxess.dll | 77795704 | 2.0.2.68 | 2.0.2.68 | libxess.dll |
| yes | <repo>\build\release\bin\libxess_fg.dll | 22957432 | 1.3.1.78 | 1.3.1.78 | libxess_fg.dll |
| yes | <repo>\build\release\bin\libxell.dll | 415368 | 1.3.2.10 | 1.3.2.10 | libxell.dll |
| yes | <repo>\build\release\bin\libxess_dx11.dll | 156016 | 2.0.2.68 | 2.0.2.68 | libxess_dx11.dll |

#### gpu_ext.xess.sr

| Key | Value |
|---|---|
| `dll_present` | yes |
| `version` | 2.0.2 |
| `context_created` | yes |
| `driver_is_optimal` | yes |
| `xefx_version` | 0.0.0 |

##### gpu_ext.xess.sr.dll

| Key | Value |
|---|---|
| `name` | libxess.dll |
| `loaded` | yes |
| `loaded_from` | <repo>\build\release\bin\libxess.dll |
| `file_version` | 2.0.2.68 |
| `product_version` | 2.0.2.68 |

##### gpu_ext.xess.sr.missing_exports (0 entries)



##### gpu_ext.xess.sr.get_version_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XESS_RESULT_SUCCESS |

##### gpu_ext.xess.sr.create_context_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XESS_RESULT_SUCCESS |

##### gpu_ext.xess.sr.is_optimal_driver_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XESS_RESULT_SUCCESS |

##### gpu_ext.xess.sr.xefx_version_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XESS_RESULT_SUCCESS |

##### gpu_ext.xess.sr.output_resolution

| Key | Value |
|---|---|
| `width` | 1920 |
| `height` | 1200 |

##### gpu_ext.xess.sr.presets (7 entries)

| preset | enum_value | scale_x | scale_y | documented_scale |
|---|---|---|---|---|
| ULTRA_PERFORMANCE | 100 | 3 | 3 | 3 |
| PERFORMANCE | 101 | 2.299 | 2.299 | 2.3 |
| BALANCED | 102 | 2 | 2 | 2 |
| QUALITY | 103 | 1.699 | 1.7 | 1.7 |
| ULTRA_QUALITY | 104 | 1.5 | 1.5 | 1.5 |
| ULTRA_QUALITY_PLUS | 105 | 1.3 | 1.299 | 1.3 |
| AA | 106 | 1 | 1 | 1 |

##### gpu_ext.xess.sr.properties

| Key | Value |
|---|---|
| `required_descriptor_count` | 249 |
| `temp_buffer_heap_size` | 23265280 |
| `temp_texture_heap_size` | 60751872 |

###### gpu_ext.xess.sr.properties.result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XESS_RESULT_SUCCESS |

##### gpu_ext.xess.sr.init

| Key | Value |
|---|---|
| `quality` | BALANCED |
| `seconds` | 10.68 |
| `ok` | yes |
| `readback_quality` | 102 |

###### gpu_ext.xess.sr.init.result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XESS_RESULT_SUCCESS |

###### gpu_ext.xess.sr.init.get_init_params_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XESS_RESULT_SUCCESS |

###### gpu_ext.xess.sr.init.readback_output

| Key | Value |
|---|---|
| `width` | 1920 |
| `height` | 1200 |

##### gpu_ext.xess.sr.destroy_context_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XESS_RESULT_SUCCESS |

#### gpu_ext.xess.fg

| Key | Value |
|---|---|
| `dll_present` | yes |
| `version` | 1.3.1 |
| `swapchain_init` | requires swapchain: xefgSwapChainD3D12InitFromSwapChain / InitFromSwapChainDesc need an IDXGISwapChain (or HWND + DXGI_SWAP_CHAIN_DESC1) and the presenting command queue; not attempted headless |
| `context_created` | yes |
| `max_supported_interpolations` | 3 |

##### gpu_ext.xess.fg.dll

| Key | Value |
|---|---|
| `name` | libxess_fg.dll |
| `loaded` | yes |
| `loaded_from` | <repo>\build\release\bin\libxess_fg.dll |
| `file_version` | 1.3.1.78 |
| `product_version` | 1.3.1.78 |

##### gpu_ext.xess.fg.missing_exports (0 entries)



##### gpu_ext.xess.fg.get_version_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XEFG_SWAPCHAIN_RESULT_SUCCESS |

##### gpu_ext.xess.fg.create_context_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XEFG_SWAPCHAIN_RESULT_SUCCESS |

##### gpu_ext.xess.fg.get_properties_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XEFG_SWAPCHAIN_RESULT_SUCCESS |

##### gpu_ext.xess.fg.d3d12_properties

| Key | Value |
|---|---|
| `required_descriptor_count` | 405 |
| `temp_buffer_heap_size` | 67108864 |
| `temp_texture_heap_size` | 42991616 |
| `constant_buffer_size` | 12976128 |
| `max_supported_interpolations` | 3 |

###### gpu_ext.xess.fg.d3d12_properties.result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XEFG_SWAPCHAIN_RESULT_SUCCESS |

###### gpu_ext.xess.fg.d3d12_properties.backbuffer

| Key | Value |
|---|---|
| `width` | 1920 |
| `height` | 1200 |

##### gpu_ext.xess.fg.destroy_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XEFG_SWAPCHAIN_RESULT_SUCCESS |

#### gpu_ext.xess.xell

| Key | Value |
|---|---|
| `dll_present` | yes |
| `version` | 1.3.2 |
| `latency_markers` | not exercised: xellSleep/xellAddMarkerData require a presenting frame loop |
| `context_created` | yes |

##### gpu_ext.xess.xell.dll

| Key | Value |
|---|---|
| `name` | libxell.dll |
| `loaded` | yes |
| `loaded_from` | <repo>\build\release\bin\libxell.dll |
| `file_version` | 1.3.2.10 |
| `product_version` | 1.3.2.10 |

##### gpu_ext.xess.xell.missing_exports (0 entries)



##### gpu_ext.xess.xell.get_version_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XELL_RESULT_SUCCESS |

##### gpu_ext.xess.xell.create_context_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XELL_RESULT_SUCCESS |

##### gpu_ext.xess.xell.default_sleep_mode

| Key | Value |
|---|---|
| `minimum_interval_us` | 0 |
| `low_latency_mode` | no |
| `low_latency_boost` | no |

###### gpu_ext.xess.xell.default_sleep_mode.result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XELL_RESULT_SUCCESS |

##### gpu_ext.xess.xell.destroy_result

| Key | Value |
|---|---|
| `code` | 0 |
| `name` | XELL_RESULT_SUCCESS |

### gpu_ext.directstorage

| Key | Value |
|---|---|
| `available` | yes |
| `sdk_version_macro` | 400 |
| `dll_present` | yes |
| `has_DStorageCreateCompressionCodec` | yes |
| `factory_created` | yes |
| `probe_seconds` | 8.167 |

#### gpu_ext.directstorage.dll

| Key | Value |
|---|---|
| `loaded` | yes |
| `loaded_from` | <repo>\build\release\bin\dstorage.dll |
| `file_version` | 1.4.2611.2305 |

##### gpu_ext.directstorage.dll.dstoragecore

| Key | Value |
|---|---|
| `present` | yes |
| `path` | <repo>\build\release\bin\dstoragecore.dll |
| `size_bytes` | 2842952 |
| `file_version` | 1.4.2611.2305 |
| `product_version` | 0.0.0.0 |

#### gpu_ext.directstorage.factory

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

#### gpu_ext.directstorage.compression_support


##### gpu_ext.directstorage.compression_support.GDEFLATE


###### gpu_ext.directstorage.compression_support.GDEFLATE.create_queue1

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

###### gpu_ext.directstorage.compression_support.GDEFLATE.support

| Key | Value |
|---|---|
| `raw` | 25 |
| `path` | gpu_optimized_driver |

###### gpu_ext.directstorage.compression_support.GDEFLATE.support.flags (3 entries)

GPU_OPTIMIZED, USES_COMPUTE_QUEUE, USES_COPY_QUEUE

##### gpu_ext.directstorage.compression_support.ZSTD


###### gpu_ext.directstorage.compression_support.ZSTD.create_queue1

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

###### gpu_ext.directstorage.compression_support.ZSTD.support

| Key | Value |
|---|---|
| `raw` | 26 |
| `path` | gpu_builtin_fallback_shader |

###### gpu_ext.directstorage.compression_support.ZSTD.support.flags (3 entries)

GPU_FALLBACK, USES_COMPUTE_QUEUE, USES_COPY_QUEUE

##### gpu_ext.directstorage.compression_support.GDEFLATE_on_legacy_CreateQueue

| Key | Value |
|---|---|
| `raw` | 25 |
| `path` | gpu_optimized_driver |

###### gpu_ext.directstorage.compression_support.GDEFLATE_on_legacy_CreateQueue.flags (3 entries)

GPU_OPTIMIZED, USES_COMPUTE_QUEUE, USES_COPY_QUEUE

#### gpu_ext.directstorage.test_file

| Key | Value |
|---|---|
| `path` | <repo>\build\release\bin\vi_dstorage_probe_8424_59b98f71f2e.bin |
| `bytes` | 268435456 |
| `write_seconds` | 0.4679 |
| `dstorage_reported_size` | 268435456 |

##### gpu_ext.directstorage.test_file.write

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

#### gpu_ext.directstorage.open_file

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

#### gpu_ext.directstorage.file_queue

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

#### gpu_ext.directstorage.memory

| Key | Value |
|---|---|
| `bytes` | 268435456 |
| `request_size` | 16777216 |
| `requests_per_iteration` | 16 |
| `completed` | yes |

##### gpu_ext.directstorage.memory.result

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

##### gpu_ext.directstorage.memory.verify

| Key | Value |
|---|---|
| `verified` | yes |
| `first_mismatch_offset` | — |

##### gpu_ext.directstorage.memory.throughput

| Key | Value |
|---|---|
| `best_gb_per_s` | 1.767 |
| `mean_gb_per_s` | 1.728 |
| `note` | informational; GB = 1e9 bytes; measured enqueue->fence completion |

###### gpu_ext.directstorage.memory.throughput.iterations (3 entries)

| seconds | gb_per_s |
|---|---|
| 0.1569 | 1.71 |
| 0.1573 | 1.707 |
| 0.1519 | 1.767 |

#### gpu_ext.directstorage.gpu_buffer

| Key | Value |
|---|---|
| `bytes` | 268435456 |
| `request_size` | 16777216 |
| `requests_per_iteration` | 16 |
| `completed` | yes |

##### gpu_ext.directstorage.gpu_buffer.create_buffer

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

##### gpu_ext.directstorage.gpu_buffer.result

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

##### gpu_ext.directstorage.gpu_buffer.verify

| Key | Value |
|---|---|
| `verified` | yes |
| `first_mismatch_offset` | — |

###### gpu_ext.directstorage.gpu_buffer.verify.readback

| Key | Value |
|---|---|
| `hresult` | 0x00000000 |
| `ok` | yes |

##### gpu_ext.directstorage.gpu_buffer.throughput

| Key | Value |
|---|---|
| `best_gb_per_s` | 1.69 |
| `mean_gb_per_s` | 1.526 |
| `note` | informational; GB = 1e9 bytes; measured enqueue->fence completion |

###### gpu_ext.directstorage.gpu_buffer.throughput.iterations (3 entries)

| seconds | gb_per_s |
|---|---|
| 0.2172 | 1.236 |
| 0.1589 | 1.69 |
| 0.1624 | 1.653 |

#### gpu_ext.directstorage.codec (2 entries)

| format | uncompressed_bytes | compressed_bytes | ratio |
|---|---|---|---|
| GDEFLATE | 8388608 | 597244 | 14.05 |
| ZSTD | 8388608 | 801359 | 10.47 |

### gpu_ext.npu

| Key | Value |
|---|---|
| `factory` | ok |
| `factory_created` | yes |
| `npu_found` | yes |
| `adapter_count` | 3 |
| `probe_seconds` | 0.1138 |

#### gpu_ext.npu.npu

| Key | Value |
|---|---|
| `luid` | 00000000:00010C0D |
| `driver_description` | Intel(R) AI Boost |
| `driver_version` | 0.0.0.0 |
| `is_hardware` | yes |
| `is_integrated` | — |
| `is_detachable` | no |
| `dedicated_adapter_memory` | 0 |
| `dedicated_system_memory` | 0 |
| `shared_system_memory` | 29470189240 |
| `is_npu` | yes |
| `npu_reason` | DXCORE_HARDWARE_TYPE_ATTRIBUTE_NPU |
| `intel_ai_boost` | yes |

##### gpu_ext.npu.npu.in_lists (2 entries)

D3D12_GENERIC_ML, WORKLOAD_ML_D3D12_NPU

##### gpu_ext.npu.npu.hardware_id_parts

| Key | Value |
|---|---|
| `vendor_id` | 0x8086 |
| `device_id` | 0x643E |
| `subsystem_id` | 0x3806 |
| `subvendor_id` | 0x17AA |
| `revision_id` | 4 |

##### gpu_ext.npu.npu.hardware_id

| Key | Value |
|---|---|
| `vendor_id` | 0x8086 |
| `device_id` | 0x643E |
| `subsys_id` | 0x380617AA |
| `revision` | 4 |

##### gpu_ext.npu.npu.memory_budget_node0


###### gpu_ext.npu.npu.memory_budget_node0.local

| Key | Value |
|---|---|
| `budget` | 28664882872 |
| `current_usage` | 0 |
| `available_for_reservation` | 14466659164 |
| `current_reservation` | 0 |

###### gpu_ext.npu.npu.memory_budget_node0.non_local

| Key | Value |
|---|---|
| `budget` | 0 |
| `current_usage` | 0 |
| `available_for_reservation` | 0 |
| `current_reservation` | 0 |

##### gpu_ext.npu.npu.attributes

| Key | Value |
|---|---|
| `D3D11_GRAPHICS` | no |
| `D3D12_GRAPHICS` | no |
| `D3D12_CORE_COMPUTE` | no |
| `D3D12_GENERIC_ML` | yes |
| `D3D12_GENERIC_MEDIA` | no |
| `HARDWARE_TYPE_GPU` | no |
| `HARDWARE_TYPE_COMPUTE_ACCELERATOR` | no |
| `HARDWARE_TYPE_NPU` | yes |
| `HARDWARE_TYPE_MEDIA_ACCELERATOR` | no |

#### gpu_ext.npu.lists


##### gpu_ext.npu.lists.D3D12_GENERIC_ML

| Key | Value |
|---|---|
| `count` | 3 |

###### gpu_ext.npu.lists.D3D12_GENERIC_ML.luids (3 entries)

00000000:0000FE9E, 00000000:00010B89, 00000000:00010C0D

##### gpu_ext.npu.lists.D3D12_CORE_COMPUTE

| Key | Value |
|---|---|
| `count` | 2 |

###### gpu_ext.npu.lists.D3D12_CORE_COMPUTE.luids (2 entries)

00000000:0000FE9E, 00000000:00010B89

##### gpu_ext.npu.lists.D3D12_GRAPHICS

| Key | Value |
|---|---|
| `count` | 2 |

###### gpu_ext.npu.lists.D3D12_GRAPHICS.luids (2 entries)

00000000:0000FE9E, 00000000:00010B89

#### gpu_ext.npu.workload_ml_npu

| Key | Value |
|---|---|
| `available` | yes |
| `count` | 1 |

##### gpu_ext.npu.workload_ml_npu.luids (1 entries)

00000000:00010C0D

#### gpu_ext.npu.adapters (3 entries)

| luid | driver_description | driver_version | is_hardware | is_integrated | is_detachable | dedicated_adapter_memory | dedicated_system_memory | shared_system_memory | is_npu |
|---|---|---|---|---|---|---|---|---|---|
| 00000000:0000FE9E | Intel(R) Arc(TM) 140V GPU (16GB) | 32.0.101.8860 | yes | yes | no | 134217728 | 0 | 29470189240 | no |
| 00000000:00010B89 | Microsoft Basic Render Driver | 10.0.26100.10032 | no | no | no | 0 | 0 | 29470189240 | no |
| 00000000:00010C0D | Intel(R) AI Boost | 0.0.0.0 | yes | — | no | 0 | 0 | 29470189240 | yes |

### gpu_ext.frame_pacing

| Key | Value |
|---|---|
| `ok` | yes |
| `tearing_supported` | yes |
| `probe_seconds` | 11.38 |

#### gpu_ext.frame_pacing.config

| Key | Value |
|---|---|
| `width` | 1280 |
| `height` | 800 |
| `vsync_frames` | 600 |
| `uncapped_frames` | 600 |
| `warmup_frames` | 30 |
| `max_frame_latency` | 1 |
| `allow_tearing` | yes |
| `offscreen` | no |

#### gpu_ext.frame_pacing.display

| Key | Value |
|---|---|
| `window_x` | 320 |
| `window_y` | 200 |
| `monitor` | \\.\DISPLAY1 |
| `mode_width` | 1920 |
| `mode_height` | 1200 |
| `refresh_hz` | 60 |
| `dwm_refresh_hz` | 100 |
| `dwm_compose_hz` | 100 |
| `dwm_refresh_period_ms` | 10 |
| `window_dpi` | 96 |
| `window_dpi_awareness` | 2 |

#### gpu_ext.frame_pacing.swapchain

| Key | Value |
|---|---|
| `swap_effect` | DXGI_SWAP_EFFECT_FLIP_DISCARD |
| `buffer_count` | 3 |
| `format` | DXGI_FORMAT_B8G8R8A8_UNORM |
| `frame_latency_waitable` | yes |
| `allow_tearing_flag` | yes |
| `max_frame_latency` | 1 |

#### gpu_ext.frame_pacing.phases (2 entries)

| name | sync_interval | present_flags | present_flags_names | requested_frames | warmup_frames | wall_seconds | measured_frames | occluded_presents | waitable_timeouts |
|---|---|---|---|---|---|---|---|---|---|
| vsync | 1 | 0 |  | 600 | 30 | 10.62 | 600 | 0 | 0 |
| uncapped_tearing | 0 | 512 | DXGI_PRESENT_ALLOW_TEARING | 600 | 30 | 0.6933 | 600 | 0 | 0 |

## host_environment

| Key | Value |
|---|---|
| `collected_utc` | 2026-12-09T04:21:07+00:00 |

### host_environment.os

| Key | Value |
|---|---|
| `Caption` | Microsoft Windows 11 Enterprise Insider Preview |
| `Version` | 10.0.26340 |
| `BuildNumber` | 26340 |
| `OSArchitecture` | 64-bit |

### host_environment.system

| Key | Value |
|---|---|
| `Manufacturer` | LENOVO |
| `Model` | 83JX |
| `SystemFamily` | Yoga Slim 7 14ILL10 |
| `TotalPhysicalMemory` | 33873780736 |

### host_environment.bios

| Key | Value |
|---|---|
| `Manufacturer` | LENOVO |
| `SMBIOSBIOSVersion` | QSCN33WW |
| `ReleaseDate` | /Date(1762300800000)/ |

### host_environment.cpu

| Key | Value |
|---|---|
| `Name` | Intel(R) Core(TM) Ultra 7 258V |
| `Caption` | Intel64 Family 6 Model 189 Stepping 1 |
| `ProcessorId` | BFEBFBFF000B06D1 |
| `NumberOfCores` | 8 |
| `NumberOfLogicalProcessors` | 8 |
| `MaxClockSpeed` | 2200 |
| `L2CacheSize` | 14336 |
| `L3CacheSize` | 12288 |

### host_environment.gpu

| Key | Value |
|---|---|
| `Name` | Intel(R) Arc(TM) 140V GPU (16GB) |
| `DriverVersion` | 32.0.101.8860 |
| `DriverDate` | /Date(1782345600000)/ |
| `PNPDeviceID` | PCI\VEN_8086&DEV_64A0&SUBSYS_383E17AA&REV_04\3&11583659&1&10 |
| `CurrentHorizontalResolution` | 1920 |
| `CurrentVerticalResolution` | 1200 |
| `CurrentRefreshRate` | 60 |
| `MaxRefreshRate` | 60 |
| `MinRefreshRate` | 60 |

### host_environment.memory_modules (8 entries)

| Manufacturer | PartNumber | Capacity | Speed | ConfiguredClockSpeed | SMBIOSMemoryType |
|---|---|---|---|---|---|
| Samsung |                      | 4294967296 | 8533 | 8533 | 35 |
| Samsung |                      | 4294967296 | 8533 | 8533 | 35 |
| Samsung |                      | 4294967296 | 8533 | 8533 | 35 |
| Samsung |                      | 4294967296 | 8533 | 8533 | 35 |
| Samsung |                      | 4294967296 | 8533 | 8533 | 35 |
| Samsung |                      | 4294967296 | 8533 | 8533 | 35 |
| Samsung |                      | 4294967296 | 8533 | 8533 | 35 |
| Samsung |                      | 4294967296 | 8533 | 8533 | 35 |

### host_environment.disks

| Key | Value |
|---|---|
| `FriendlyName` | SAMSUNG MZAL81T0HFLB-00BL2 |
| `MediaType` | SSD |
| `BusType` | NVMe |
| `Size` | 1024209543168 |
| `HealthStatus` | Healthy |

### host_environment.volumes

| Key | Value |
|---|---|
| `DriveLetter` | C |
| `FileSystem` | NTFS |
| `Size` | 1021821579264 |
| `SizeRemaining` | 68474441728 |

### host_environment.npu_pnp

| Key | Value |
|---|---|
| `FriendlyName` | Intel(R) AI Boost |
| `Status` | OK |
| `InstanceId` | PCI\VEN_8086&DEV_643E&SUBSYS_380617AA&REV_04\3&11583659&1&58 |

### host_environment.defender

| Key | Value |
|---|---|
| `AMServiceEnabled` | yes |
| `AntivirusEnabled` | yes |
| `RealTimeProtectionEnabled` | yes |
| `AntivirusSignatureVersion` | 1.465.8.0 |
| `AMProductVersion` | 4.18.26110.5 |

### host_environment.power

| Key | Value |
|---|---|
| `active_scheme` | Power Scheme GUID: 381b4222-f694-41f0-9685-ff5bb260df2e  (Balanced) |

#### host_environment.power.battery

| Key | Value |
|---|---|
| `Name` | L23C4PF3 |
| `EstimatedChargeRemaining` | 79 |
| `BatteryStatus` | 2 |

#### host_environment.power.power_mode_overlay

| Key | Value |
|---|---|
| `ac` | ded574b5-45a0-4f42-8737-46345c09c238 |
| `dc` | 961cc777-2547-4f9d-8174-7d86181b8a7a |
| `on_ac` | yes |
| `ac_mode` | best_performance |
| `dc_mode` | best_power_efficiency |

### host_environment.wsl (3 entries)

NAME      STATE           VERSION, * Ubuntu    Running         2,   Debian    Stopped         2

### host_environment.toolchain

| Key | Value |
|---|---|
| `vs` | C:\Program Files\Microsoft Visual Studio\18\Community |
| `msvc` | 14.51.36231 |
| `cmake` | cmake version 4.5.1 |
| `ninja` | 1.13.2.git.kitware.jobserver-pipe-1 |
| `python` | 3.14.3 |
| `git` | git version 2.55.0.windows.3 |
| `gh` | gh version 2.97.0 (2026-07-31) |

#### host_environment.toolchain.sdk

| Key | Value |
|---|---|
| `version` | 10.0.28000.0 |
| `bin` | <repo>\third_party\winsdk\c\bin\10.0.28000.0\x64 |
| `source` | nuget |

##### host_environment.toolchain.sdk.include (5 entries)

<repo>\third_party\winsdk\c\Include\10.0.28000.0\ucrt, <repo>\third_party\winsdk\c\Include\10.0.28000.0\um, <repo>\third_party\winsdk\c\Include\10.0.28000.0\shared, <repo>\third_party\winsdk\c\Include\10.0.28000.0\winrt, <repo>\third_party\winsdk\c\Include\10.0.28000.0\cppwinrt

##### host_environment.toolchain.sdk.lib (2 entries)

<repo>\third_party\winsdk_x64\c\ucrt\x64, <repo>\third_party\winsdk_x64\c\um\x64

#### host_environment.toolchain.msvc_header_overlay (1 entries)

__msvc_doom_core.hpp

#### host_environment.toolchain.pinned_deps

| Key | Value |
|---|---|
| `Microsoft.Direct3D.D3D12` | 1.621.0 |
| `Microsoft.Direct3D.DXC` | 1.10.2611.19 |
| `Microsoft.Direct3D.DirectStorage` | 1.4.0 |
| `Microsoft.Windows.SDK.CPP` | 10.0.28000.3231 |
| `Microsoft.Windows.SDK.CPP.x64` | 10.0.28000.3231 |
| `WinPixEventRuntime` | 1.0.240308001 |
| `https://github.com/zyantific/zydis.git` | v4.1.1 |
| `intel/xess@v3.0.2` | v3.0.2 |

#### host_environment.toolchain.msvc_header_integrity


##### host_environment.toolchain.msvc_header_integrity.counts

| Key | Value |
|---|---|
| `identical` | 302 |
| `differs_text` | 0 |
| `CORRUPT` | 1 |
| `missing_locally` | 0 |
| `extra_locally` | 33 |

##### host_environment.toolchain.msvc_header_integrity.corrupt (1 entries)

__msvc_doom_core.hpp

### host_environment.gta_v_pc


#### host_environment.gta_v_pc.registry (0 entries)



#### host_environment.gta_v_pc.paths (0 entries)


