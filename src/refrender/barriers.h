#pragma once
// Resource transitions for the reference renderer in either barrier model.
//   enhanced: ID3D12GraphicsCommandList7::Barrier with explicit sync/access/layout (default; the Arc 140V reports
//             D3D12_OPTIONS12.EnhancedBarriersSupported = TRUE, config/hardware_profile.json:1143);
//   legacy:   vi::gpu::transition / vi::gpu::uav_barrier (ResourceBarrier).
// Textures are created in COMMON (= LAYOUT_COMMON), which both models interpret identically, and the renderer
// tracks each texture's current use itself. The D3D12 debug layer with GPU-based validation checks both models on the
// headless path (test_refrender_gbv, needs Graphics Tools); the windowed path (swap-chain back buffers, present paths)
// is not run under it, and there byte equality of the two models is only a proxy on a UMA driver that may tolerate
// missing barriers.
#include <cstdint>
#include <vector>

#include "vi/gpu/d3d12_common.h"

namespace vi::refrender::detail {

enum class Use : uint8_t {
  Common,           // creation state; also the "nothing pending" source
  Present,          // swap-chain back buffer handed to DXGI
  RenderTarget,
  DepthWrite,
  ShaderResource,   // read by any shader stage
  UnorderedAccess,
  CopySource,
  CopyDest,
};

class Barriers {
 public:
  // `cl` must support ID3D12GraphicsCommandList7 when `enhanced` (throws GpuError otherwise).
  Barriers(ID3D12GraphicsCommandList* cl, bool enhanced);

  // Queues a transition of every subresource of `res` and updates `state`. No-op when state == after.
  void transition(ID3D12Resource* res, Use& state, Use after);
  // Queues a UAV -> UAV write-after-write/read-after-write dependency on `res`.
  void uav(ID3D12Resource* res);
  // Records the queued barriers (enhanced: one Barrier call per flush).
  void flush();

  bool enhanced() const { return enhanced_; }

 private:
  ID3D12GraphicsCommandList* cl_;
  vi::gpu::ComPtr<ID3D12GraphicsCommandList7> cl7_;
  bool enhanced_;
  std::vector<D3D12_TEXTURE_BARRIER> pending_;
};

}  // namespace vi::refrender::detail
