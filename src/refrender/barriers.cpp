#include "barriers.h"

#include "vi/gpu/device.h"

namespace vi::refrender::detail {

namespace {

struct Enhanced {
  D3D12_BARRIER_SYNC sync;
  D3D12_BARRIER_ACCESS access;
  D3D12_BARRIER_LAYOUT layout;
};

// Sync/access/layout of a use. Common/Present carry no pending GPU work of ours: SYNC_NONE + ACCESS_NO_ACCESS
// (the pairing the enhanced-barriers model requires for "nothing before" / "nothing after").
Enhanced enhanced_of(Use u) {
  switch (u) {
    case Use::Common: return {D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_LAYOUT_COMMON};
    case Use::Present: return {D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_LAYOUT_PRESENT};
    case Use::RenderTarget:
      return {D3D12_BARRIER_SYNC_RENDER_TARGET, D3D12_BARRIER_ACCESS_RENDER_TARGET, D3D12_BARRIER_LAYOUT_RENDER_TARGET};
    case Use::DepthWrite:
      return {D3D12_BARRIER_SYNC_DEPTH_STENCIL, D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE,
              D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE};
    case Use::ShaderResource:
      return {D3D12_BARRIER_SYNC_ALL_SHADING, D3D12_BARRIER_ACCESS_SHADER_RESOURCE,
              D3D12_BARRIER_LAYOUT_SHADER_RESOURCE};
    case Use::UnorderedAccess:
      return {D3D12_BARRIER_SYNC_ALL_SHADING, D3D12_BARRIER_ACCESS_UNORDERED_ACCESS,
              D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS};
    case Use::CopySource:
      return {D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_SOURCE, D3D12_BARRIER_LAYOUT_COPY_SOURCE};
    case Use::CopyDest:
      return {D3D12_BARRIER_SYNC_COPY, D3D12_BARRIER_ACCESS_COPY_DEST, D3D12_BARRIER_LAYOUT_COPY_DEST};
  }
  return {D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS, D3D12_BARRIER_LAYOUT_COMMON};
}

D3D12_RESOURCE_STATES legacy_of(Use u) {
  switch (u) {
    case Use::Common: return D3D12_RESOURCE_STATE_COMMON;
    case Use::Present: return D3D12_RESOURCE_STATE_PRESENT;
    case Use::RenderTarget: return D3D12_RESOURCE_STATE_RENDER_TARGET;
    case Use::DepthWrite: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
    case Use::ShaderResource:
      return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    case Use::UnorderedAccess: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case Use::CopySource: return D3D12_RESOURCE_STATE_COPY_SOURCE;
    case Use::CopyDest: return D3D12_RESOURCE_STATE_COPY_DEST;
  }
  return D3D12_RESOURCE_STATE_COMMON;
}

D3D12_BARRIER_SUBRESOURCE_RANGE all_subresources() {
  D3D12_BARRIER_SUBRESOURCE_RANGE r{};
  r.IndexOrFirstMipLevel = 0xffffffffu;  // with NumMipLevels == 0: every subresource
  return r;
}

}  // namespace

Barriers::Barriers(ID3D12GraphicsCommandList* cl, bool enhanced) : cl_(cl), enhanced_(enhanced) {
  if (enhanced_) VI_GPU_CHECK(cl_->QueryInterface(IID_PPV_ARGS(&cl7_)));
}

void Barriers::transition(ID3D12Resource* res, Use& state, Use after) {
  if (state == after) return;
  if (enhanced_) {
    const Enhanced b = enhanced_of(state), a = enhanced_of(after);
    D3D12_TEXTURE_BARRIER t{};
    t.SyncBefore = b.sync;
    t.SyncAfter = a.sync;
    t.AccessBefore = b.access;
    t.AccessAfter = a.access;
    t.LayoutBefore = b.layout;
    t.LayoutAfter = a.layout;
    t.pResource = res;
    t.Subresources = all_subresources();
    t.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE;
    pending_.push_back(t);
  } else {
    vi::gpu::transition(cl_, res, legacy_of(state), legacy_of(after));
  }
  state = after;
}

void Barriers::uav(ID3D12Resource* res) {
  if (enhanced_) {
    const Enhanced u = enhanced_of(Use::UnorderedAccess);
    D3D12_TEXTURE_BARRIER t{};
    t.SyncBefore = u.sync;
    t.SyncAfter = u.sync;
    t.AccessBefore = u.access;
    t.AccessAfter = u.access;
    t.LayoutBefore = u.layout;
    t.LayoutAfter = u.layout;
    t.pResource = res;
    t.Subresources = all_subresources();
    t.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE;
    pending_.push_back(t);
  } else {
    vi::gpu::uav_barrier(cl_, res);
  }
}

void Barriers::flush() {
  if (!enhanced_ || pending_.empty()) return;
  D3D12_BARRIER_GROUP g{};
  g.Type = D3D12_BARRIER_TYPE_TEXTURE;
  g.NumBarriers = static_cast<UINT32>(pending_.size());
  g.pTextureBarriers = pending_.data();
  cl7_->Barrier(1, &g);
  pending_.clear();
}

}  // namespace vi::refrender::detail
