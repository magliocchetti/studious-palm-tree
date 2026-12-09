#include "vi/gpu/shaders.h"

#include <iterator>

// Generated at build time by DXC (-Fh): each defines `const unsigned char g_<name>[] = {...}` (internal
// linkage), containing a signed DXIL container.
#include "cb_gather_cs.h"
#include "copy_cs.h"
#include "empty_cs.h"
#include "fma_cs.h"
#include "fullscreen_vs.h"
#include "solid_ps.h"
#include "transform_cs.h"
#include "transform_cs_sm610.h"
#include "transform_cs_sm68.h"
#include "transform_cs_sm69.h"
#include "triangle_vs.h"

namespace vi::gpu {
namespace {

struct Entry {
  const unsigned char* data;
  size_t size;
  const char* name;
  const char* profile;
};

// Order must match ShaderId.
const Entry kShaders[] = {
    {g_transform_cs, sizeof g_transform_cs, "transform_cs", "cs_6_6"},
    {g_fma_cs, sizeof g_fma_cs, "fma_cs", "cs_6_6"},
    {g_copy_cs, sizeof g_copy_cs, "copy_cs", "cs_6_6"},
    {g_empty_cs, sizeof g_empty_cs, "empty_cs", "cs_6_6"},
    {g_cb_gather_cs, sizeof g_cb_gather_cs, "cb_gather_cs", "cs_6_6"},
    {g_triangle_vs, sizeof g_triangle_vs, "triangle_vs", "vs_6_6"},
    {g_fullscreen_vs, sizeof g_fullscreen_vs, "fullscreen_vs", "vs_6_6"},
    {g_solid_ps, sizeof g_solid_ps, "solid_ps", "ps_6_6"},
    {g_transform_cs_sm68, sizeof g_transform_cs_sm68, "transform_cs_sm68", "cs_6_8"},
    {g_transform_cs_sm69, sizeof g_transform_cs_sm69, "transform_cs_sm69", "cs_6_9"},
    {g_transform_cs_sm610, sizeof g_transform_cs_sm610, "transform_cs_sm610", "cs_6_10"},
};
static_assert(std::size(kShaders) == static_cast<size_t>(ShaderId::Count), "kShaders must match ShaderId");

const Entry& entry(ShaderId id) {
  const auto i = static_cast<size_t>(id);
  return kShaders[i < std::size(kShaders) ? i : 0];
}

}  // namespace

std::span<const uint8_t> shader_bytes(ShaderId id) {
  const Entry& e = entry(id);
  return {e.data, e.size};
}

D3D12_SHADER_BYTECODE shader_bytecode(ShaderId id) {
  const Entry& e = entry(id);
  return D3D12_SHADER_BYTECODE{e.data, e.size};
}

const char* shader_name(ShaderId id) { return entry(id).name; }
const char* shader_profile(ShaderId id) { return entry(id).profile; }

}  // namespace vi::gpu
