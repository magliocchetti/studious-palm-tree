#include "vi/gpu/kernels.h"

#include <climits>
#include <cstring>
#include <string>

#include "vi/gpu/caps.h"
#include "vi/gpu/device.h"
#include "vi/gpu/pso_cache.h"

namespace vi::gpu {

RootSignature create_root_signature(ID3D12Device* device, const D3D12_ROOT_SIGNATURE_DESC1& desc) {
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC v{};
  v.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  v.Desc_1_1 = desc;
  ComPtr<ID3DBlob> blob, errors;
  const HRESULT hr = D3D12SerializeVersionedRootSignature(&v, &blob, &errors);
  if (FAILED(hr)) {
    std::string msg = "D3D12SerializeVersionedRootSignature failed";
    if (errors && errors->GetBufferSize())
      msg += ": " + std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
    throw GpuError(msg, hr);
  }
  RootSignature rs;
  const auto* p = static_cast<const uint8_t*>(blob->GetBufferPointer());
  rs.blob.assign(p, p + blob->GetBufferSize());
  rs.hash = fnv1a64(rs.blob.data(), rs.blob.size());
  VI_GPU_CHECK(device->CreateRootSignature(0, rs.blob.data(), rs.blob.size(), IID_PPV_ARGS(&rs.rs)));
  return rs;
}

RootSignature create_compute_root_signature(ID3D12Device* device) {
  D3D12_ROOT_PARAMETER1 params[4]{};
  params[compute_root::kConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[compute_root::kConstants].Constants.ShaderRegister = 0;  // b0
  params[compute_root::kConstants].Constants.RegisterSpace = 0;
  params[compute_root::kConstants].Constants.Num32BitValues = compute_root::kNumConstants;
  params[compute_root::kConstants].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  // Root SRV/CBV data does not change while a list referencing it executes; UAV data is written by the
  // GPU itself, so it is VOLATILE (the 1.1 default for UAVs, spelled out here).
  params[compute_root::kSrv].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  params[compute_root::kSrv].Descriptor.ShaderRegister = 0;  // t0
  params[compute_root::kSrv].Descriptor.RegisterSpace = 0;
  params[compute_root::kSrv].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  params[compute_root::kSrv].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  params[compute_root::kUav].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  params[compute_root::kUav].Descriptor.ShaderRegister = 0;  // u0
  params[compute_root::kUav].Descriptor.RegisterSpace = 0;
  params[compute_root::kUav].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  params[compute_root::kUav].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  params[compute_root::kCbv].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
  params[compute_root::kCbv].Descriptor.ShaderRegister = 1;  // b1
  params[compute_root::kCbv].Descriptor.RegisterSpace = 0;
  params[compute_root::kCbv].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  params[compute_root::kCbv].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  D3D12_ROOT_SIGNATURE_DESC1 desc{};
  desc.NumParameters = 4;
  desc.pParameters = params;
  desc.NumStaticSamplers = 0;
  desc.pStaticSamplers = nullptr;
  desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
  RootSignature rs = create_root_signature(device, desc);
  rs.rs->SetName(L"vi.compute_root_signature");
  return rs;
}

RootSignature create_graphics_root_signature(ID3D12Device* device) {
  D3D12_ROOT_PARAMETER1 params[1]{};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[0].Constants.ShaderRegister = 0;  // b0
  params[0].Constants.RegisterSpace = 0;
  params[0].Constants.Num32BitValues = graphics_root::kNumConstants;
  params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

  D3D12_ROOT_SIGNATURE_DESC1 desc{};
  desc.NumParameters = 1;
  desc.pParameters = params;
  // Vertices come from SV_VertexID: no input layout. Deny unused stages so the driver can skip them.
  desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
               D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
               D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS |
               D3D12_ROOT_SIGNATURE_FLAG_DENY_AMPLIFICATION_SHADER_ROOT_ACCESS |
               D3D12_ROOT_SIGNATURE_FLAG_DENY_MESH_SHADER_ROOT_ACCESS;
  RootSignature rs = create_root_signature(device, desc);
  rs.rs->SetName(L"vi.graphics_root_signature");
  return rs;
}

D3D12_COMPUTE_PIPELINE_STATE_DESC compute_pso_desc(const RootSignature& rs, ShaderId cs) {
  D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
  d.pRootSignature = rs.get();
  d.CS = shader_bytecode(cs);
  d.NodeMask = 0;
  d.CachedPSO = {nullptr, 0};
  d.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
  return d;
}

D3D12_GRAPHICS_PIPELINE_STATE_DESC solid_pso_desc(const RootSignature& rs, ShaderId vs, ShaderId ps,
                                                  DXGI_FORMAT rt_format) {
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = rs.get();
  d.VS = shader_bytecode(vs);
  d.PS = shader_bytecode(ps);
  d.BlendState.AlphaToCoverageEnable = FALSE;
  d.BlendState.IndependentBlendEnable = FALSE;
  for (D3D12_RENDER_TARGET_BLEND_DESC& rt : d.BlendState.RenderTarget) {
    rt.BlendEnable = FALSE;
    rt.LogicOpEnable = FALSE;
    rt.SrcBlend = D3D12_BLEND_ONE;
    rt.DestBlend = D3D12_BLEND_ZERO;
    rt.BlendOp = D3D12_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D12_BLEND_ONE;
    rt.DestBlendAlpha = D3D12_BLEND_ZERO;
    rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    rt.LogicOp = D3D12_LOGIC_OP_NOOP;
    rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  }
  d.SampleMask = UINT_MAX;
  d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  d.RasterizerState.FrontCounterClockwise = FALSE;
  d.RasterizerState.DepthBias = D3D12_DEFAULT_DEPTH_BIAS;
  d.RasterizerState.DepthBiasClamp = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
  d.RasterizerState.SlopeScaledDepthBias = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
  d.RasterizerState.DepthClipEnable = TRUE;
  d.RasterizerState.MultisampleEnable = FALSE;
  d.RasterizerState.AntialiasedLineEnable = FALSE;
  d.RasterizerState.ForcedSampleCount = 0;
  d.RasterizerState.ConservativeRaster = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
  d.DepthStencilState.DepthEnable = FALSE;
  d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
  d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
  d.DepthStencilState.StencilEnable = FALSE;
  d.DepthStencilState.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
  d.DepthStencilState.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
  const D3D12_DEPTH_STENCILOP_DESC keep{D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                        D3D12_COMPARISON_FUNC_ALWAYS};
  d.DepthStencilState.FrontFace = keep;
  d.DepthStencilState.BackFace = keep;
  d.InputLayout = {nullptr, 0};
  d.IBStripCutValue = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = rt_format;
  d.DSVFormat = DXGI_FORMAT_UNKNOWN;
  d.SampleDesc.Count = 1;
  d.SampleDesc.Quality = 0;
  d.NodeMask = 0;
  d.CachedPSO = {nullptr, 0};
  d.Flags = D3D12_PIPELINE_STATE_FLAG_NONE;
  return d;
}

ComPtr<ID3D12PipelineState> create_compute_pso(ID3D12Device* device, const RootSignature& rs, ShaderId cs) {
  const D3D12_COMPUTE_PIPELINE_STATE_DESC d = compute_pso_desc(rs, cs);
  ComPtr<ID3D12PipelineState> pso;
  VI_GPU_CHECK(device->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso)));
  pso->SetName(to_wide(shader_name(cs)).c_str());
  return pso;
}

ComPtr<ID3D12PipelineState> create_graphics_pso(ID3D12Device* device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
  ComPtr<ID3D12PipelineState> pso;
  VI_GPU_CHECK(device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)));
  return pso;
}

NullBindings::NullBindings(ID3D12Device* device) {
  read = create_buffer(device, 256, heap_properties(D3D12_HEAP_TYPE_DEFAULT), D3D12_RESOURCE_STATE_COMMON,
                       D3D12_RESOURCE_FLAG_NONE, L"vi.null_read");
  uav = create_buffer(device, 256, heap_properties(D3D12_HEAP_TYPE_DEFAULT), D3D12_RESOURCE_STATE_COMMON,
                      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, L"vi.null_uav");
}

void bind_compute(ID3D12GraphicsCommandList* cl, const RootSignature& rs, ID3D12PipelineState* pso,
                  const ComputeArgs& args, const NullBindings& nulls) {
  cl->SetComputeRootSignature(rs.get());
  cl->SetPipelineState(pso);
  cl->SetComputeRoot32BitConstants(compute_root::kConstants, compute_root::kNumConstants, args.constants.data(), 0);
  const D3D12_GPU_VIRTUAL_ADDRESS null_read = nulls.read->GetGPUVirtualAddress();
  cl->SetComputeRootShaderResourceView(compute_root::kSrv, args.srv ? args.srv : null_read);
  cl->SetComputeRootUnorderedAccessView(compute_root::kUav, args.uav ? args.uav : nulls.uav->GetGPUVirtualAddress());
  cl->SetComputeRootConstantBufferView(compute_root::kCbv, args.cbv ? args.cbv : null_read);
}

void record_transform(ID3D12GraphicsCommandList* cl, const RootSignature& rs, ID3D12PipelineState* transform_pso,
                      const NullBindings& nulls, uint32_t count, uint32_t mul, uint32_t add, uint32_t mode,
                      D3D12_GPU_VIRTUAL_ADDRESS src, D3D12_GPU_VIRTUAL_ADDRESS dst) {
  constexpr uint32_t kGroup = 256;              // VI_CS_GROUP
  constexpr uint32_t kMaxGroups = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
  constexpr uint32_t kChunk = kGroup * kMaxGroups;
  bool first = true;
  for (uint32_t base = 0; base < count;) {
    const uint32_t n = (count - base) < kChunk ? (count - base) : kChunk;
    ComputeArgs a;
    a.constants = {count, mul, add, mode, base, 0, 0, 0};
    a.srv = src;
    a.uav = dst;
    if (first) {
      bind_compute(cl, rs, transform_pso, a, nulls);
      first = false;
    } else {
      // Chunks write disjoint ranges: no UAV barrier needed between them.
      cl->SetComputeRoot32BitConstants(compute_root::kConstants, compute_root::kNumConstants, a.constants.data(), 0);
    }
    cl->Dispatch((n + kGroup - 1) / kGroup, 1, 1);
    base += n;
  }
}

vi::json::Value verify_shader_models(Device& dev) {
  ID3D12Device* d = dev.d3d();
  const D3D_SHADER_MODEL reported = query_highest_shader_model(d);
  vi::json::Value r;
  r["reported_highest"] = shader_model_string(reported);
  const RootSignature rs = create_compute_root_signature(d);
  const NullBindings nulls(d);
  struct Variant {
    ShaderId id;
    D3D_SHADER_MODEL sm;
  };
  const Variant variants[] = {{ShaderId::TransformCS, D3D_SHADER_MODEL_6_6},
                              {ShaderId::TransformCS_SM68, D3D_SHADER_MODEL_6_8},
                              {ShaderId::TransformCS_SM69, D3D_SHADER_MODEL_6_9},
                              {ShaderId::TransformCS_SM610, D3D_SHADER_MODEL_6_10}};
  D3D_SHADER_MODEL highest_ok = D3D_SHADER_MODEL_NONE;
  vi::json::Value& list = r["variants"];
  for (const Variant& v : variants) {
    vi::json::Value e;
    e["profile"] = shader_profile(v.id);
    if (v.sm > reported) {
      e["result"] = "above_reported";
      list.push(std::move(e));
      continue;
    }
    const D3D12_COMPUTE_PIPELINE_STATE_DESC desc = compute_pso_desc(rs, v.id);
    ComPtr<ID3D12PipelineState> pso;
    const HRESULT hr = d->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso));
    if (FAILED(hr)) {
      e["result"] = "pso_failed";
      e["hresult"] = hr_string(hr);
      list.push(std::move(e));
      continue;
    }
    constexpr uint32_t N = 1000 + 7;
    ComPtr<ID3D12Resource> out = create_buffer(d, N * 4, heap_properties(D3D12_HEAP_TYPE_DEFAULT),
                                               D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                               L"vi.sm_verify");
    CommandContext ctx(d, D3D12_COMMAND_LIST_TYPE_DIRECT);
    record_transform(ctx.list(), rs, pso.Get(), nulls, N, 7, 3, 0, 0, out->GetGPUVirtualAddress());
    dev.queue().execute_and_wait(ctx);
    const auto bytes = readback_buffer(dev, out.Get(), 0, N * 4);
    uint32_t bad = 0;
    for (uint32_t i = 0; i < N; ++i) {
      uint32_t x;
      std::memcpy(&x, bytes.data() + i * 4, 4);
      bad += x != i * 7 + 3;
    }
    e["result"] = bad == 0 ? "executed_ok" : "wrong_results";
    if (bad == 0 && v.sm > highest_ok) highest_ok = v.sm;
    list.push(std::move(e));
  }
  r["highest_verified_by_execution"] = shader_model_string(highest_ok);
  return r;
}

}  // namespace vi::gpu
