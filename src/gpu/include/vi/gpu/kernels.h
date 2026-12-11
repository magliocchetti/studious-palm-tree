#pragma once
// Root signatures, PSO descriptions and binding helpers for the built-in shaders (shared by tests,
// microbench and probe).
#include <array>
#include <cstdint>
#include <vector>

#include "vi/core/json.h"
#include "vi/gpu/d3d12_common.h"
#include "vi/gpu/shaders.h"

namespace vi::gpu {

class Device;

struct RootSignature {
  ComPtr<ID3D12RootSignature> rs;
  std::vector<uint8_t> blob;  // serialized form (identity for PSO cache keys)
  uint64_t hash = 0;          // FNV-1a 64 of `blob`

  ID3D12RootSignature* get() const { return rs.Get(); }
};

// Serializes (version 1.1) + creates + hashes. Throws GpuError (with the serializer message) on failure.
RootSignature create_root_signature(ID3D12Device* device, const D3D12_ROOT_SIGNATURE_DESC1& desc);

// Compute layout shared by every built-in compute shader (see shaders/common.hlsli):
namespace compute_root {
inline constexpr UINT kConstants = 0;     // 8 x 32-bit root constants, b0
inline constexpr UINT kSrv = 1;           // root SRV (raw buffer), t0
inline constexpr UINT kUav = 2;           // root UAV (raw buffer), u0
inline constexpr UINT kCbv = 3;           // root CBV, b1
inline constexpr UINT kNumConstants = 8;
inline constexpr uint32_t kGroupSize = 256;  // threads per group of the 1D kernels: VI_CS_GROUP in common.hlsli
}  // namespace compute_root
RootSignature create_compute_root_signature(ID3D12Device* device);

// Graphics layout: [0] = 8 x 32-bit root constants (b0, all stages). No input assembler layout.
namespace graphics_root {
inline constexpr UINT kConstants = 0;
inline constexpr UINT kNumConstants = 8;
}  // namespace graphics_root
RootSignature create_graphics_root_signature(ID3D12Device* device);

D3D12_COMPUTE_PIPELINE_STATE_DESC compute_pso_desc(const RootSignature& rs, ShaderId cs);
// Opaque, no depth, cull none, triangle list, 1 RT of `rt_format`.
D3D12_GRAPHICS_PIPELINE_STATE_DESC solid_pso_desc(const RootSignature& rs, ShaderId vs, ShaderId ps,
                                                  DXGI_FORMAT rt_format);

ComPtr<ID3D12PipelineState> create_compute_pso(ID3D12Device* device, const RootSignature& rs, ShaderId cs);
ComPtr<ID3D12PipelineState> create_graphics_pso(ID3D12Device* device, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d);

// Small DEFAULT buffers bound to root parameters a kernel does not use, so every root parameter is
// always initialized (debug layer / GPU-based validation friendly). `read` backs SRV + CBV slots (read
// states combine under implicit promotion), `uav` backs the UAV slot (must not alias a read binding).
struct NullBindings {
  explicit NullBindings(ID3D12Device* device);
  ComPtr<ID3D12Resource> read;
  ComPtr<ID3D12Resource> uav;
};

struct ComputeArgs {
  std::array<uint32_t, compute_root::kNumConstants> constants{};
  D3D12_GPU_VIRTUAL_ADDRESS srv = 0;  // 0 -> null binding
  D3D12_GPU_VIRTUAL_ADDRESS uav = 0;
  D3D12_GPU_VIRTUAL_ADDRESS cbv = 0;  // must be 256-byte aligned
};

// Sets root signature, PSO and all four compute root parameters.
void bind_compute(ID3D12GraphicsCommandList* cl, const RootSignature& rs, ID3D12PipelineState* pso,
                  const ComputeArgs& args, const NullBindings& nulls);

// Records dispatches of TransformCS covering `count` uint32 elements (chunked to the 65535-group limit).
// mode 0 = fill (dst[i] = i*mul+add), mode 1 = transform (dst[i] = src[i]*mul+add).
void record_transform(ID3D12GraphicsCommandList* cl, const RootSignature& rs, ID3D12PipelineState* transform_pso,
                      const NullBindings& nulls, uint32_t count, uint32_t mul, uint32_t add, uint32_t mode,
                      D3D12_GPU_VIRTUAL_ADDRESS src, D3D12_GPU_VIRTUAL_ADDRESS dst);

// For each embedded TransformCS variant (cs_6_6, cs_6_8, cs_6_9, cs_6_10) whose model is <= the reported
// HighestShaderModel: create the PSO and run it, verifying the output exactly. This proves which shader
// models the runtime + driver really accept (as opposed to merely report). Variants above the reported
// model are not attempted (that would be an API misuse) and are listed as "above_reported".
vi::json::Value verify_shader_models(Device& dev);

}  // namespace vi::gpu
