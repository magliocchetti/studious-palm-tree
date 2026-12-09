#pragma once
// Capability dump. Every CheckFeatureSupport query tolerates failure: an unsupported/unknown feature is
// recorded as {"supported": false, "hresult": "..."} and the dump continues (never aborts).
#include "vi/core/json.h"
#include "vi/gpu/d3d12_common.h"

namespace vi::gpu {

// Memory architecture facts that drive the UMA allocator strategy.
struct MemoryArchitecture {
  bool queried = false;          // D3D12_FEATURE_ARCHITECTURE1 succeeded
  bool uma = false;
  bool cache_coherent_uma = false;
  bool tile_based_renderer = false;
  bool isolated_mmu = false;
  bool gpu_upload_heap = false;  // D3D12_OPTIONS16::GPUUploadHeapSupported
};

MemoryArchitecture query_memory_architecture(ID3D12Device* device);

// Highest D3D_SHADER_MODEL the runtime+driver accept, probing from D3D_HIGHEST_SHADER_MODEL downward
// (runtimes older than the headers return E_INVALIDARG for enum values they do not know).
// Returns D3D_SHADER_MODEL_NONE if nothing succeeded.
D3D_SHADER_MODEL query_highest_shader_model(ID3D12Device* device);

// Full capability dump: adapter desc, UMD version, video memory info, ARCHITECTURE1, max feature level,
// highest shader model, root signature version, every D3D12_OPTIONS..OPTIONS22 struct field-by-field,
// SHADER_CACHE, GPU_VIRTUAL_ADDRESS_SUPPORT, SERIALIZATION, EXISTING_HEAPS, misc single-flag features,
// heap-type -> custom-heap-property mapping, VARIABLE_GROUPSHARED_LIMITS ("variable_groupshared_limits"), and a
// "summary" of the headline tiers (summary.max_groupshared_cs_bytes is null when that query fails).
vi::json::Value query_caps(ID3D12Device* device, IDXGIAdapter1* adapter);

}  // namespace vi::gpu
