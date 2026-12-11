#pragma once
// Runs translated kernels (vi/gpu_xlat/hlsl_emitter.h) on the D3D12 device through vi_gpu.
//
//   vi::gpu_xlat::dispatch::Executor ex(device);
//   auto sh = hlsl::translate(co, co.kernels[0], ex.emit_options({64, 1, 1}));
//   auto prog = ex.load(*sh, *hlsl::compile(*sh));
//   auto r = dispatch::run_corpus(ex, *prog, kernel.info, corpus_kernel, launch, args);   // args updated in place
//
// Memory (UMA, CacheCoherentUMA = 0 on the Arc 140V, config/hardware_profile.json): the kernarg segment and the
// initial arena image are written once, sequentially, into CPU-write / GPU-read buffers of vi::gpu::UmaAllocator
// (GPU upload heap: write-combined, never read on the CPU); the arena itself lives in a default-heap UAV that the
// GPU fills from that image by a copy; results come back through vi::gpu::readback_buffer. Root parameters follow
// hlsl::abi (root constants, root SRV, two root UAVs).
//
// VAs: the shader sees the arena at kArenaBase and the kernarg segment at kKernargBase. kArenaBase sits 4 KiB below a
// 4 GiB boundary, so every buffer placed past the first 4 KiB of the arena is addressed with a carry into the high
// dword (the v_add_co_u32 / v_add_co_ci_u32 pairs of the corpus).
#if !VI_GPU_XLAT_HAVE_GPU
#error "vi/gpu_xlat/dispatch.h needs vi_gpu (VI_GPU_XLAT_HAVE_GPU=1)"
#endif

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "vi/gpu/device.h"
#include "vi/gpu/uma_allocator.h"
#include "vi/gpu_xlat/hlsl_emitter.h"
#include "vi/gpu_xlat/interp.h"

namespace vi::gpu_xlat::dispatch {

inline constexpr uint64_t kArenaBase = 0x0000'0012'FFFF'F000ull;
inline constexpr uint64_t kKernargBase = 0x0000'0034'0000'0000ull;
inline constexpr uint64_t kArenaAlignment = 256;
// Default step budget per wave (hlsl::abi::kMaxSteps; one step per dispatcher case run - a block, or the part of one
// between s_barriers and LDS sync points): a non-terminating kernel stops with a StepLimit fault instead of running
// into the Windows GPU timeout, and the waves waiting for it at s_barrier are released; the corpus kernels' loops run a
// few iterations each.
inline constexpr uint32_t kDefaultMaxSteps = 1u << 20;

struct Fault {
  hlsl::abi::FaultKind kind = hlsl::abi::FaultKind::None;
  uint64_t pc = 0;
  std::optional<uint32_t> lane;
  uint64_t address = 0;
  uint32_t wave = 0;
  std::array<uint32_t, 3> workgroup{};
};

struct Error {
  std::string message;
  std::optional<Fault> fault;  // set when the shader reported a fault
};

// Arena offsets of buffers of the given sizes (kArenaAlignment-aligned, in order); VA = kArenaBase + offset.
std::vector<uint64_t> arena_layout(std::span<const size_t> sizes);

struct Program {
  hlsl::Shader shader;
  vi::gpu::ComPtr<ID3D12RootSignature> root_signature;
  vi::gpu::ComPtr<ID3D12PipelineState> pso;
};

class Executor {
 public:
  explicit Executor(vi::gpu::Device& device);

  // MaxGroupSharedMemoryPerGroupCS when the device runs cs_6_10, else hlsl::kDefaultGroupSharedBytes.
  uint32_t max_groupshared_bytes() const { return max_groupshared_; }
  hlsl::EmitOptions emit_options(std::array<uint32_t, 3> workgroup_size) const;

  // Root signature (embedded in the DXIL) + compute PSO. A PSO the runtime or driver rejects is an Error.
  std::expected<Program, Error> load(const hlsl::Shader& shader, std::span<const uint8_t> dxil) const;

  // Copies `buffers` into the arena at arena_layout(their sizes), runs grid[0] x grid[1] x grid[2] work-groups with
  // `kernarg` as the kernarg segment and copies the arena back into `buffers`. A shader fault, a GPU timeout or a
  // device removal is an Error (buffers are then left unchanged).
  std::expected<void, Error> run(const Program& p, std::array<uint32_t, 3> grid, std::span<const uint8_t> kernarg,
                                 std::span<const std::span<uint8_t>> buffers,
                                 uint32_t max_steps = kDefaultMaxSteps) const;

 private:
  vi::gpu::Device& dev_;
  vi::gpu::UmaAllocator alloc_;
  uint32_t max_groupshared_ = hlsl::kDefaultGroupSharedBytes;
};

// The corpus contract on the GPU, mirroring interp::run_corpus: buffer arguments are placed in the arena, their VAs
// and the other arguments form the kernarg segment (interp::build_kernarg), and `args` holds the final memory
// contents afterwards. `p` must have been emitted for d.workgroup_size.
std::expected<void, Error> run_corpus(const Executor& ex, const Program& p, const ir::KernelInfo& info,
                                      const interp::CorpusKernel& ck, const interp::Dispatch& d,
                                      std::vector<std::vector<uint8_t>>& args);

std::string describe(const Error& e);

}  // namespace vi::gpu_xlat::dispatch
