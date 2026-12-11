#include "vi/gpu/caps.h"

#include <cstdio>
#include <string>
#include <vector>

#include "vi/gpu/device.h"

// Every struct, field and enumerator below was checked against the pinned Agility SDK d3d12.h
// (D3D12_SDK_VERSION 621). Queries tolerate failure: an unknown feature (older runtime) or one the driver
// rejects produces {"supported": false, "hresult": ...} and the dump continues.

namespace vi::gpu {
namespace {

using vi::json::Value;

#define VI_ENUM_CASE(x) \
  case x: return #x;

std::string unknown_enum(int v) { return "UNKNOWN(" + std::to_string(v) + ")"; }

std::string ename(D3D12_TILED_RESOURCES_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_TILED_RESOURCES_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_TILED_RESOURCES_TIER_1)
    VI_ENUM_CASE(D3D12_TILED_RESOURCES_TIER_2)
    VI_ENUM_CASE(D3D12_TILED_RESOURCES_TIER_3)
    VI_ENUM_CASE(D3D12_TILED_RESOURCES_TIER_4)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_RESOURCE_BINDING_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_RESOURCE_BINDING_TIER_1)
    VI_ENUM_CASE(D3D12_RESOURCE_BINDING_TIER_2)
    VI_ENUM_CASE(D3D12_RESOURCE_BINDING_TIER_3)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_CONSERVATIVE_RASTERIZATION_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_CONSERVATIVE_RASTERIZATION_TIER_1)
    VI_ENUM_CASE(D3D12_CONSERVATIVE_RASTERIZATION_TIER_2)
    VI_ENUM_CASE(D3D12_CONSERVATIVE_RASTERIZATION_TIER_3)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_CROSS_NODE_SHARING_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_CROSS_NODE_SHARING_TIER_1_EMULATED)
    VI_ENUM_CASE(D3D12_CROSS_NODE_SHARING_TIER_1)
    VI_ENUM_CASE(D3D12_CROSS_NODE_SHARING_TIER_2)
    VI_ENUM_CASE(D3D12_CROSS_NODE_SHARING_TIER_3)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_RESOURCE_HEAP_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_RESOURCE_HEAP_TIER_1)
    VI_ENUM_CASE(D3D12_RESOURCE_HEAP_TIER_2)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_1)
    VI_ENUM_CASE(D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_2)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_VIEW_INSTANCING_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_VIEW_INSTANCING_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_VIEW_INSTANCING_TIER_1)
    VI_ENUM_CASE(D3D12_VIEW_INSTANCING_TIER_2)
    VI_ENUM_CASE(D3D12_VIEW_INSTANCING_TIER_3)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_SHARED_RESOURCE_COMPATIBILITY_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_SHARED_RESOURCE_COMPATIBILITY_TIER_0)
    VI_ENUM_CASE(D3D12_SHARED_RESOURCE_COMPATIBILITY_TIER_1)
    VI_ENUM_CASE(D3D12_SHARED_RESOURCE_COMPATIBILITY_TIER_2)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_RENDER_PASS_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_RENDER_PASS_TIER_0)
    VI_ENUM_CASE(D3D12_RENDER_PASS_TIER_1)
    VI_ENUM_CASE(D3D12_RENDER_PASS_TIER_2)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_RAYTRACING_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_RAYTRACING_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_RAYTRACING_TIER_1_0)
    VI_ENUM_CASE(D3D12_RAYTRACING_TIER_1_1)
    VI_ENUM_CASE(D3D12_RAYTRACING_TIER_1_2)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_VARIABLE_SHADING_RATE_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_VARIABLE_SHADING_RATE_TIER_1)
    VI_ENUM_CASE(D3D12_VARIABLE_SHADING_RATE_TIER_2)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_MESH_SHADER_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_MESH_SHADER_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_MESH_SHADER_TIER_1)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_SAMPLER_FEEDBACK_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_SAMPLER_FEEDBACK_TIER_0_9)
    VI_ENUM_CASE(D3D12_SAMPLER_FEEDBACK_TIER_1_0)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_WAVE_MMA_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_WAVE_MMA_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_WAVE_MMA_TIER_1_0)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_TRI_STATE v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_TRI_STATE_UNKNOWN)
    VI_ENUM_CASE(D3D12_TRI_STATE_FALSE)
    VI_ENUM_CASE(D3D12_TRI_STATE_TRUE)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_RECREATE_AT_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_RECREATE_AT_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_RECREATE_AT_TIER_1)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_WORK_GRAPHS_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_WORK_GRAPHS_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_WORK_GRAPHS_TIER_1_0)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_EXECUTE_INDIRECT_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_EXECUTE_INDIRECT_TIER_1_0)
    VI_ENUM_CASE(D3D12_EXECUTE_INDIRECT_TIER_1_1)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_HEAP_SERIALIZATION_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_HEAP_SERIALIZATION_TIER_0)
    VI_ENUM_CASE(D3D12_HEAP_SERIALIZATION_TIER_10)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_TIGHT_ALIGNMENT_TIER v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_TIGHT_ALIGNMENT_TIER_NOT_SUPPORTED)
    VI_ENUM_CASE(D3D12_TIGHT_ALIGNMENT_TIER_1)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_CPU_PAGE_PROPERTY v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_CPU_PAGE_PROPERTY_UNKNOWN)
    VI_ENUM_CASE(D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE)
    VI_ENUM_CASE(D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE)
    VI_ENUM_CASE(D3D12_CPU_PAGE_PROPERTY_WRITE_BACK)
  }
  return unknown_enum(v);
}
std::string ename(D3D12_MEMORY_POOL v) {
  switch (v) {
    VI_ENUM_CASE(D3D12_MEMORY_POOL_UNKNOWN)
    VI_ENUM_CASE(D3D12_MEMORY_POOL_L0)
    VI_ENUM_CASE(D3D12_MEMORY_POOL_L1)
  }
  return unknown_enum(v);
}
std::string ename(D3D_ROOT_SIGNATURE_VERSION v) {
  switch (v) {
    case D3D_ROOT_SIGNATURE_VERSION_1_0: return "1.0";
    case D3D_ROOT_SIGNATURE_VERSION_1_1: return "1.1";
    case D3D_ROOT_SIGNATURE_VERSION_1_2: return "1.2";
  }
  return unknown_enum(v);
}
#undef VI_ENUM_CASE

struct FlagName {
  unsigned bit;
  const char* name;
};
#define VI_FLAG(x) {static_cast<unsigned>(x), #x}

Value flags_value(unsigned value, std::initializer_list<FlagName> names) {
  Value v;
  v["raw"] = value;
  Value set = Value::array();
  unsigned known = 0;
  for (const auto& f : names) {
    known |= f.bit;
    if (f.bit && (value & f.bit) == f.bit) set.push(f.name);
  }
  if (value & ~known) set.push("UNKNOWN_BITS(" + std::to_string(value & ~known) + ")");
  v["flags"] = std::move(set);
  return v;
}

Value min_precision_flags(D3D12_SHADER_MIN_PRECISION_SUPPORT f) {
  return flags_value(static_cast<unsigned>(f), {VI_FLAG(D3D12_SHADER_MIN_PRECISION_SUPPORT_10_BIT),
                                                VI_FLAG(D3D12_SHADER_MIN_PRECISION_SUPPORT_16_BIT)});
}
Value command_list_support_flags(D3D12_COMMAND_LIST_SUPPORT_FLAGS f) {
  return flags_value(static_cast<unsigned>(f), {VI_FLAG(D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT),
                                                VI_FLAG(D3D12_COMMAND_LIST_SUPPORT_FLAG_BUNDLE),
                                                VI_FLAG(D3D12_COMMAND_LIST_SUPPORT_FLAG_COMPUTE),
                                                VI_FLAG(D3D12_COMMAND_LIST_SUPPORT_FLAG_COPY),
                                                VI_FLAG(D3D12_COMMAND_LIST_SUPPORT_FLAG_VIDEO_DECODE),
                                                VI_FLAG(D3D12_COMMAND_LIST_SUPPORT_FLAG_VIDEO_PROCESS),
                                                VI_FLAG(D3D12_COMMAND_LIST_SUPPORT_FLAG_VIDEO_ENCODE)});
}
Value shader_cache_flags(D3D12_SHADER_CACHE_SUPPORT_FLAGS f) {
  return flags_value(static_cast<unsigned>(f), {VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_SINGLE_PSO),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_LIBRARY),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_INPROC_CACHE),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_AUTOMATIC_DISK_CACHE),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_DRIVER_MANAGED_CACHE),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_SHADER_CONTROL_CLEAR),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_SHADER_SESSION_DELETE),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_EXPLICIT_DRIVER_CACHE),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_TRIM_WHEN_FULL),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_RESERVE_MAXIMUM_SIZE),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_STORE_OVERWRITE),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_DELETE_BY_DESC),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_STORE_DO_NOT_EVICT),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_SESSION_INFO),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_TRIM_TO),
                                                VI_FLAG(D3D12_SHADER_CACHE_SUPPORT_SESSION_DESC1)});
}
#undef VI_FLAG

Value failure(HRESULT hr) {
  Value v;
  v["supported"] = false;
  v["hresult"] = hr_string(hr);
  return v;
}

template <class T>
HRESULT check(ID3D12Device* d, D3D12_FEATURE f, T& data) {
  return d->CheckFeatureSupport(f, &data, sizeof(T));
}

// Field emitters: B = BOOL, U = UINT, E = enum (readable name).
#define VI_B(field) o[#field] = (s.field != FALSE)
#define VI_U(field) o[#field] = static_cast<uint64_t>(s.field)
#define VI_E(field) o[#field] = ename(s.field)

// Runs one CheckFeatureSupport; on success `body` fills `o` from `s`.
#define VI_FEATURE(out, key, FEATURE, TYPE, init, body) \
  do {                                                  \
    TYPE s{};                                           \
    init;                                               \
    const HRESULT hr_ = check(device, FEATURE, s);      \
    if (SUCCEEDED(hr_)) {                               \
      Value o;                                          \
      o["supported"] = true;                            \
      body;                                             \
      out[key] = std::move(o);                          \
    } else {                                            \
      out[key] = failure(hr_);                          \
    }                                                   \
  } while (0)

Value video_memory(IDXGIAdapter1* adapter) {
  Value v;
  ComPtr<IDXGIAdapter3> a3;
  if (FAILED(adapter->QueryInterface(IID_PPV_ARGS(&a3)))) {
    v["supported"] = false;
    return v;
  }
  auto seg = [&](DXGI_MEMORY_SEGMENT_GROUP g) {
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    const HRESULT hr = a3->QueryVideoMemoryInfo(0, g, &info);
    if (FAILED(hr)) return failure(hr);
    Value s;
    s["budget_bytes"] = info.Budget;
    s["current_usage_bytes"] = info.CurrentUsage;
    s["available_for_reservation_bytes"] = info.AvailableForReservation;
    s["current_reservation_bytes"] = info.CurrentReservation;
    return s;
  };
  v["local"] = seg(DXGI_MEMORY_SEGMENT_GROUP_LOCAL);
  v["non_local"] = seg(DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL);
  return v;
}

}  // namespace

MemoryArchitecture query_memory_architecture(ID3D12Device* device) {
  MemoryArchitecture m;
  D3D12_FEATURE_DATA_ARCHITECTURE1 a{};
  a.NodeIndex = 0;
  if (SUCCEEDED(check(device, D3D12_FEATURE_ARCHITECTURE1, a))) {
    m.queried = true;
    m.uma = a.UMA != FALSE;
    m.cache_coherent_uma = a.CacheCoherentUMA != FALSE;
    m.tile_based_renderer = a.TileBasedRenderer != FALSE;
    m.isolated_mmu = a.IsolatedMMU != FALSE;
  } else {
    D3D12_FEATURE_DATA_ARCHITECTURE a0{};
    a0.NodeIndex = 0;
    if (SUCCEEDED(check(device, D3D12_FEATURE_ARCHITECTURE, a0))) {
      m.queried = true;
      m.uma = a0.UMA != FALSE;
      m.cache_coherent_uma = a0.CacheCoherentUMA != FALSE;
      m.tile_based_renderer = a0.TileBasedRenderer != FALSE;
    }
  }
  D3D12_FEATURE_DATA_D3D12_OPTIONS16 o16{};
  if (SUCCEEDED(check(device, D3D12_FEATURE_D3D12_OPTIONS16, o16))) m.gpu_upload_heap = o16.GPUUploadHeapSupported != FALSE;
  return m;
}

D3D_SHADER_MODEL query_highest_shader_model(ID3D12Device* device) {
  // Probe downward: a runtime that predates an enum value rejects it with E_INVALIDARG; on success the
  // runtime lowers HighestShaderModel to what the driver supports.
  static constexpr D3D_SHADER_MODEL kModels[] = {
      D3D_HIGHEST_SHADER_MODEL, D3D_SHADER_MODEL_6_9, D3D_SHADER_MODEL_6_8, D3D_SHADER_MODEL_6_7,
      D3D_SHADER_MODEL_6_6,     D3D_SHADER_MODEL_6_5, D3D_SHADER_MODEL_6_4, D3D_SHADER_MODEL_6_3,
      D3D_SHADER_MODEL_6_2,     D3D_SHADER_MODEL_6_1, D3D_SHADER_MODEL_6_0, D3D_SHADER_MODEL_5_1};
  for (D3D_SHADER_MODEL sm : kModels) {
    D3D12_FEATURE_DATA_SHADER_MODEL d{sm};
    if (SUCCEEDED(check(device, D3D12_FEATURE_SHADER_MODEL, d))) return d.HighestShaderModel;
  }
  return D3D_SHADER_MODEL_NONE;
}

Value query_caps(ID3D12Device* device, IDXGIAdapter1* adapter) {
  Value caps;

  // ---- adapter / driver ----
  if (adapter) {
    const AdapterInfo ai = query_adapter_info(adapter);
    caps["adapter"] = ai.to_json();
    Value drv;
    drv["umd_version"] = ai.umd_version_valid ? Value(ai.umd_version) : Value("unavailable");
    drv["query"] = "IDXGIAdapter::CheckInterfaceSupport(__uuidof(IDXGIDevice))";
    caps["driver"] = std::move(drv);
    caps["video_memory"] = video_memory(adapter);
  }

  // ---- architecture ----
  VI_FEATURE(caps, "architecture1", D3D12_FEATURE_ARCHITECTURE1, D3D12_FEATURE_DATA_ARCHITECTURE1, s.NodeIndex = 0, {
    VI_U(NodeIndex);
    VI_B(TileBasedRenderer);
    VI_B(UMA);
    VI_B(CacheCoherentUMA);
    VI_B(IsolatedMMU);
  });

  // ---- feature level (drop levels the runtime may not know, highest first) ----
  {
    const D3D_FEATURE_LEVEL all[] = {D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0,
                                     D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    const UINT kLevels = static_cast<UINT>(std::size(all));
    HRESULT hr = E_FAIL;
    for (UINT first = 0; first < kLevels; ++first) {
      D3D12_FEATURE_DATA_FEATURE_LEVELS fl{};
      fl.NumFeatureLevels = kLevels - first;
      fl.pFeatureLevelsRequested = all + first;
      hr = check(device, D3D12_FEATURE_FEATURE_LEVELS, fl);
      if (SUCCEEDED(hr)) {
        caps["max_feature_level"] = feature_level_string(fl.MaxSupportedFeatureLevel);
        break;
      }
    }
    if (FAILED(hr)) caps["max_feature_level"] = failure(hr);
  }

  // ---- shader model ----
  const D3D_SHADER_MODEL sm = query_highest_shader_model(device);
  caps["highest_shader_model"] = shader_model_string(sm);
  caps["header_highest_shader_model"] = shader_model_string(D3D_HIGHEST_SHADER_MODEL);

  // ---- root signature ----
  {
    HRESULT hr = E_FAIL;
    for (D3D_ROOT_SIGNATURE_VERSION v :
         {D3D_ROOT_SIGNATURE_VERSION_1_2, D3D_ROOT_SIGNATURE_VERSION_1_1, D3D_ROOT_SIGNATURE_VERSION_1_0}) {
      D3D12_FEATURE_DATA_ROOT_SIGNATURE rs{v};
      hr = check(device, D3D12_FEATURE_ROOT_SIGNATURE, rs);
      if (SUCCEEDED(hr)) {
        caps["root_signature"] = ename(rs.HighestVersion);
        break;
      }
    }
    if (FAILED(hr)) caps["root_signature"] = failure(hr);
  }

  // ---- D3D12_OPTIONS .. D3D12_OPTIONS22 (every one present in the Agility 1.621 header) ----
  Value& opt = caps["options"];
  VI_FEATURE(opt, "D3D12_OPTIONS", D3D12_FEATURE_D3D12_OPTIONS, D3D12_FEATURE_DATA_D3D12_OPTIONS, (void)0, {
    VI_B(DoublePrecisionFloatShaderOps);
    VI_B(OutputMergerLogicOp);
    o["MinPrecisionSupport"] = min_precision_flags(s.MinPrecisionSupport);
    VI_E(TiledResourcesTier);
    VI_E(ResourceBindingTier);
    VI_B(PSSpecifiedStencilRefSupported);
    VI_B(TypedUAVLoadAdditionalFormats);
    VI_B(ROVsSupported);
    VI_E(ConservativeRasterizationTier);
    VI_U(MaxGPUVirtualAddressBitsPerResource);
    VI_B(StandardSwizzle64KBSupported);
    VI_E(CrossNodeSharingTier);
    VI_B(CrossAdapterRowMajorTextureSupported);
    VI_B(VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation);
    VI_E(ResourceHeapTier);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS1", D3D12_FEATURE_D3D12_OPTIONS1, D3D12_FEATURE_DATA_D3D12_OPTIONS1, (void)0, {
    VI_B(WaveOps);
    VI_U(WaveLaneCountMin);
    VI_U(WaveLaneCountMax);
    VI_U(TotalLaneCount);
    VI_B(ExpandedComputeResourceStates);
    VI_B(Int64ShaderOps);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS2", D3D12_FEATURE_D3D12_OPTIONS2, D3D12_FEATURE_DATA_D3D12_OPTIONS2, (void)0, {
    VI_B(DepthBoundsTestSupported);
    VI_E(ProgrammableSamplePositionsTier);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS3", D3D12_FEATURE_D3D12_OPTIONS3, D3D12_FEATURE_DATA_D3D12_OPTIONS3, (void)0, {
    VI_B(CopyQueueTimestampQueriesSupported);
    VI_B(CastingFullyTypedFormatSupported);
    o["WriteBufferImmediateSupportFlags"] = command_list_support_flags(s.WriteBufferImmediateSupportFlags);
    VI_E(ViewInstancingTier);
    VI_B(BarycentricsSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS4", D3D12_FEATURE_D3D12_OPTIONS4, D3D12_FEATURE_DATA_D3D12_OPTIONS4, (void)0, {
    VI_B(MSAA64KBAlignedTextureSupported);
    VI_E(SharedResourceCompatibilityTier);
    VI_B(Native16BitShaderOpsSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS5", D3D12_FEATURE_D3D12_OPTIONS5, D3D12_FEATURE_DATA_D3D12_OPTIONS5, (void)0, {
    VI_B(SRVOnlyTiledResourceTier3);
    VI_E(RenderPassesTier);
    VI_E(RaytracingTier);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS6", D3D12_FEATURE_D3D12_OPTIONS6, D3D12_FEATURE_DATA_D3D12_OPTIONS6, (void)0, {
    VI_B(AdditionalShadingRatesSupported);
    VI_B(PerPrimitiveShadingRateSupportedWithViewportIndexing);
    VI_E(VariableShadingRateTier);
    VI_U(ShadingRateImageTileSize);
    VI_B(BackgroundProcessingSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS7", D3D12_FEATURE_D3D12_OPTIONS7, D3D12_FEATURE_DATA_D3D12_OPTIONS7, (void)0, {
    VI_E(MeshShaderTier);
    VI_E(SamplerFeedbackTier);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS8", D3D12_FEATURE_D3D12_OPTIONS8, D3D12_FEATURE_DATA_D3D12_OPTIONS8, (void)0,
             { VI_B(UnalignedBlockTexturesSupported); });
  VI_FEATURE(opt, "D3D12_OPTIONS9", D3D12_FEATURE_D3D12_OPTIONS9, D3D12_FEATURE_DATA_D3D12_OPTIONS9, (void)0, {
    VI_B(MeshShaderPipelineStatsSupported);
    VI_B(MeshShaderSupportsFullRangeRenderTargetArrayIndex);
    VI_B(AtomicInt64OnTypedResourceSupported);
    VI_B(AtomicInt64OnGroupSharedSupported);
    VI_B(DerivativesInMeshAndAmplificationShadersSupported);
    VI_E(WaveMMATier);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS10", D3D12_FEATURE_D3D12_OPTIONS10, D3D12_FEATURE_DATA_D3D12_OPTIONS10, (void)0, {
    VI_B(VariableRateShadingSumCombinerSupported);
    VI_B(MeshShaderPerPrimitiveShadingRateSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS11", D3D12_FEATURE_D3D12_OPTIONS11, D3D12_FEATURE_DATA_D3D12_OPTIONS11, (void)0,
             { VI_B(AtomicInt64OnDescriptorHeapResourceSupported); });
  VI_FEATURE(opt, "D3D12_OPTIONS12", D3D12_FEATURE_D3D12_OPTIONS12, D3D12_FEATURE_DATA_D3D12_OPTIONS12, (void)0, {
    VI_E(MSPrimitivesPipelineStatisticIncludesCulledPrimitives);
    VI_B(EnhancedBarriersSupported);
    VI_B(RelaxedFormatCastingSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS13", D3D12_FEATURE_D3D12_OPTIONS13, D3D12_FEATURE_DATA_D3D12_OPTIONS13, (void)0, {
    VI_B(UnrestrictedBufferTextureCopyPitchSupported);
    VI_B(UnrestrictedVertexElementAlignmentSupported);
    VI_B(InvertedViewportHeightFlipsYSupported);
    VI_B(InvertedViewportDepthFlipsZSupported);
    VI_B(TextureCopyBetweenDimensionsSupported);
    VI_B(AlphaBlendFactorSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS14", D3D12_FEATURE_D3D12_OPTIONS14, D3D12_FEATURE_DATA_D3D12_OPTIONS14, (void)0, {
    VI_B(AdvancedTextureOpsSupported);
    VI_B(WriteableMSAATexturesSupported);
    VI_B(IndependentFrontAndBackStencilRefMaskSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS15", D3D12_FEATURE_D3D12_OPTIONS15, D3D12_FEATURE_DATA_D3D12_OPTIONS15, (void)0, {
    VI_B(TriangleFanSupported);
    VI_B(DynamicIndexBufferStripCutSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS16", D3D12_FEATURE_D3D12_OPTIONS16, D3D12_FEATURE_DATA_D3D12_OPTIONS16, (void)0, {
    VI_B(DynamicDepthBiasSupported);
    VI_B(GPUUploadHeapSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS17", D3D12_FEATURE_D3D12_OPTIONS17, D3D12_FEATURE_DATA_D3D12_OPTIONS17, (void)0, {
    VI_B(NonNormalizedCoordinateSamplersSupported);
    VI_B(ManualWriteTrackingResourceSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS18", D3D12_FEATURE_D3D12_OPTIONS18, D3D12_FEATURE_DATA_D3D12_OPTIONS18, (void)0,
             { VI_B(RenderPassesValid); });
  VI_FEATURE(opt, "D3D12_OPTIONS19", D3D12_FEATURE_D3D12_OPTIONS19, D3D12_FEATURE_DATA_D3D12_OPTIONS19, (void)0, {
    VI_B(MismatchingOutputDimensionsSupported);
    VI_U(SupportedSampleCountsWithNoOutputs);
    VI_B(PointSamplingAddressesNeverRoundUp);
    VI_B(RasterizerDesc2Supported);
    VI_B(NarrowQuadrilateralLinesSupported);
    VI_B(AnisoFilterWithPointMipSupported);
    VI_U(MaxSamplerDescriptorHeapSize);
    VI_U(MaxSamplerDescriptorHeapSizeWithStaticSamplers);
    VI_U(MaxViewDescriptorHeapSize);
    VI_B(ComputeOnlyCustomHeapSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS20", D3D12_FEATURE_D3D12_OPTIONS20, D3D12_FEATURE_DATA_D3D12_OPTIONS20, (void)0, {
    VI_B(ComputeOnlyWriteWatchSupported);
    VI_E(RecreateAtTier);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS21", D3D12_FEATURE_D3D12_OPTIONS21, D3D12_FEATURE_DATA_D3D12_OPTIONS21, (void)0, {
    VI_E(WorkGraphsTier);
    VI_E(ExecuteIndirectTier);
    VI_B(SampleCmpGradientAndBiasSupported);
    VI_B(ExtendedCommandInfoSupported);
  });
  VI_FEATURE(opt, "D3D12_OPTIONS22", D3D12_FEATURE_D3D12_OPTIONS22, D3D12_FEATURE_DATA_D3D12_OPTIONS22, (void)0, {
    VI_B(ShaderExecutionReorderingActuallyReorders);
    VI_B(CreateByteOffsetViewsSupported);
    VI_U(Max1DDispatchSize);
    VI_U(Max1DDispatchMeshSize);
  });

  // ---- other feature queries ----
  Value& feat = caps["features"];
  VI_FEATURE(feat, "SHADER_CACHE", D3D12_FEATURE_SHADER_CACHE, D3D12_FEATURE_DATA_SHADER_CACHE, (void)0,
             { o["SupportFlags"] = shader_cache_flags(s.SupportFlags); });
  VI_FEATURE(feat, "GPU_VIRTUAL_ADDRESS_SUPPORT", D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT,
             D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT, (void)0, {
               VI_U(MaxGPUVirtualAddressBitsPerResource);
               VI_U(MaxGPUVirtualAddressBitsPerProcess);
             });
  VI_FEATURE(feat, "SERIALIZATION", D3D12_FEATURE_SERIALIZATION, D3D12_FEATURE_DATA_SERIALIZATION, s.NodeIndex = 0, {
    VI_U(NodeIndex);
    VI_E(HeapSerializationTier);
  });
  VI_FEATURE(feat, "EXISTING_HEAPS", D3D12_FEATURE_EXISTING_HEAPS, D3D12_FEATURE_DATA_EXISTING_HEAPS, (void)0,
             { VI_B(Supported); });
  VI_FEATURE(feat, "DISPLAYABLE", D3D12_FEATURE_DISPLAYABLE, D3D12_FEATURE_DATA_DISPLAYABLE, (void)0, {
    VI_B(DisplayableTexture);
    VI_E(SharedResourceCompatibilityTier);
  });
  VI_FEATURE(feat, "CROSS_NODE", D3D12_FEATURE_CROSS_NODE, D3D12_FEATURE_DATA_CROSS_NODE, (void)0, {
    VI_E(SharingTier);
    VI_B(AtomicShaderInstructions);
  });
  VI_FEATURE(feat, "PREDICATION", D3D12_FEATURE_PREDICATION, D3D12_FEATURE_DATA_PREDICATION, (void)0,
             { VI_B(Supported); });
  VI_FEATURE(feat, "HARDWARE_COPY", D3D12_FEATURE_HARDWARE_COPY, D3D12_FEATURE_DATA_HARDWARE_COPY, (void)0,
             { VI_B(Supported); });
  VI_FEATURE(feat, "D3D12_TIGHT_ALIGNMENT", D3D12_FEATURE_D3D12_TIGHT_ALIGNMENT, D3D12_FEATURE_DATA_TIGHT_ALIGNMENT,
             (void)0, { VI_E(SupportTier); });
  VI_FEATURE(feat, "APPLICATION_SPECIFIC_DRIVER_STATE", D3D12_FEATURE_APPLICATION_SPECIFIC_DRIVER_STATE,
             D3D12_FEATURE_DATA_APPLICATION_SPECIFIC_DRIVER_STATE, (void)0, { VI_B(Supported); });
  VI_FEATURE(feat, "BYTECODE_BYPASS_HASH_SUPPORTED", D3D12_FEATURE_BYTECODE_BYPASS_HASH_SUPPORTED,
             D3D12_FEATURE_DATA_BYTECODE_BYPASS_HASH_SUPPORTED, (void)0, { VI_B(Supported); });
  VI_FEATURE(feat, "EXPLICIT_PSDBS", D3D12_FEATURE_EXPLICIT_PSDBS, D3D12_FEATURE_DATA_EXPLICIT_PSDBS, (void)0,
             { VI_B(ExplicitPsdbsSupported); });
  // Variable groupshared memory limits (D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS = 72, Agility d3d12.h:2780;
  // struct :42923-42928). Older runtimes reject the enum (E_INVALIDARG) -> {"supported": false, "hresult"}.
  VI_FEATURE(caps, "variable_groupshared_limits", D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS,
             D3D12_FEATURE_DATA_VARIABLE_GROUPSHARED_LIMITS, (void)0, {
               VI_U(MaxGroupSharedMemoryPerGroupCS);
               VI_U(MaxGroupSharedMemoryPerGroupAS);
               VI_U(MaxGroupSharedMemoryPerGroupMS);
             });
  // Queue priority support: direct + compute at HIGH / GLOBAL_REALTIME.
  {
    Value& qp = feat["COMMAND_QUEUE_PRIORITY"];
    struct Q {
      const char* key;
      D3D12_COMMAND_LIST_TYPE type;
      UINT prio;
    };
    const Q qs[] = {{"direct_high", D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_HIGH},
                    {"direct_global_realtime", D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME},
                    {"compute_high", D3D12_COMMAND_LIST_TYPE_COMPUTE, D3D12_COMMAND_QUEUE_PRIORITY_HIGH},
                    {"compute_global_realtime", D3D12_COMMAND_LIST_TYPE_COMPUTE,
                     D3D12_COMMAND_QUEUE_PRIORITY_GLOBAL_REALTIME}};
    for (const Q& q : qs) {
      VI_FEATURE(qp, q.key, D3D12_FEATURE_COMMAND_QUEUE_PRIORITY, D3D12_FEATURE_DATA_COMMAND_QUEUE_PRIORITY,
                 (s.CommandListType = q.type, s.Priority = q.prio), { VI_B(PriorityForTypeIsSupported); });
    }
  }

  // ---- what the standard heap types map to on this adapter (custom-heap equivalents) ----
  {
    Value& hp = caps["heap_properties"];
    struct H {
      const char* key;
      D3D12_HEAP_TYPE type;
    };
    for (const H& h : {H{"DEFAULT", D3D12_HEAP_TYPE_DEFAULT}, H{"UPLOAD", D3D12_HEAP_TYPE_UPLOAD},
                       H{"READBACK", D3D12_HEAP_TYPE_READBACK}}) {
      const D3D12_HEAP_PROPERTIES p = device->GetCustomHeapProperties(0, h.type);
      Value e;
      e["CPUPageProperty"] = ename(p.CPUPageProperty);
      e["MemoryPoolPreference"] = ename(p.MemoryPoolPreference);
      hp[h.key] = std::move(e);
    }
  }

  // ---- summary of the headline items ----
  {
    Value sum;
    const MemoryArchitecture m = query_memory_architecture(device);
    sum["uma"] = m.uma;
    sum["cache_coherent_uma"] = m.cache_coherent_uma;
    sum["gpu_upload_heap"] = m.gpu_upload_heap;
    if (const Value* fl = caps.find("max_feature_level")) sum["max_feature_level"] = *fl;
    sum["highest_shader_model"] = shader_model_string(sm);
    if (const Value* rs = caps.find("root_signature")) sum["root_signature"] = *rs;

    D3D12_FEATURE_DATA_D3D12_OPTIONS1 o1{};
    if (SUCCEEDED(check(device, D3D12_FEATURE_D3D12_OPTIONS1, o1))) {
      sum["wave_lane_count_min"] = o1.WaveLaneCountMin;
      sum["wave_lane_count_max"] = o1.WaveLaneCountMax;
      sum["total_lane_count"] = o1.TotalLaneCount;
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5{};
    sum["raytracing_tier"] =
        SUCCEEDED(check(device, D3D12_FEATURE_D3D12_OPTIONS5, o5)) ? Value(ename(o5.RaytracingTier)) : Value("unsupported");
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 o6{};
    sum["variable_shading_rate_tier"] = SUCCEEDED(check(device, D3D12_FEATURE_D3D12_OPTIONS6, o6))
                                            ? Value(ename(o6.VariableShadingRateTier))
                                            : Value("unsupported");
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 o7{};
    if (SUCCEEDED(check(device, D3D12_FEATURE_D3D12_OPTIONS7, o7))) {
      sum["mesh_shader_tier"] = ename(o7.MeshShaderTier);
      sum["sampler_feedback_tier"] = ename(o7.SamplerFeedbackTier);
    } else {
      sum["mesh_shader_tier"] = "unsupported";
      sum["sampler_feedback_tier"] = "unsupported";
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS12 o12{};
    sum["enhanced_barriers"] =
        SUCCEEDED(check(device, D3D12_FEATURE_D3D12_OPTIONS12, o12)) && o12.EnhancedBarriersSupported != FALSE;
    D3D12_FEATURE_DATA_D3D12_OPTIONS21 o21{};
    sum["work_graphs_tier"] = SUCCEEDED(check(device, D3D12_FEATURE_D3D12_OPTIONS21, o21))
                                  ? Value(ename(o21.WorkGraphsTier))
                                  : Value("unsupported");
    D3D12_FEATURE_DATA_VARIABLE_GROUPSHARED_LIMITS gs{};
    sum["max_groupshared_cs_bytes"] = SUCCEEDED(check(device, D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS, gs))
                                          ? Value(static_cast<uint64_t>(gs.MaxGroupSharedMemoryPerGroupCS))
                                          : Value(nullptr);
    caps["summary"] = std::move(sum);
  }
  return caps;
}

#undef VI_B
#undef VI_U
#undef VI_E
#undef VI_FEATURE

}  // namespace vi::gpu
