// D3D12 execution of translated kernels (vi/gpu_xlat/dispatch.h). Built only with vi_gpu.
#if VI_GPU_XLAT_HAVE_GPU
#include "vi/gpu_xlat/dispatch.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

#include "vi/gpu/caps.h"

namespace vi::gpu_xlat::dispatch {

namespace {

namespace abi = hlsl::abi;

uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

std::string hex(uint64_t v) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "0x%llx", static_cast<unsigned long long>(v));
  return buf;
}

// [GroupSharedLimit] needs cs_6_10; D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS (Agility d3d12.h:2780, :42923) gives
// the device's limit (49152 bytes measured on the Arc 140V, docs/PHASE1_DESIGN.md wave-0 notes).
uint32_t query_groupshared_limit(ID3D12Device* device) {
  if (vi::gpu::query_highest_shader_model(device) < D3D_SHADER_MODEL_6_10) return hlsl::kDefaultGroupSharedBytes;
  D3D12_FEATURE_DATA_VARIABLE_GROUPSHARED_LIMITS gs{};
  if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_VARIABLE_GROUPSHARED_LIMITS, &gs, sizeof gs))) {
    return hlsl::kDefaultGroupSharedBytes;
  }
  return std::max(gs.MaxGroupSharedMemoryPerGroupCS, hlsl::kDefaultGroupSharedBytes);
}

std::unexpected<Error> fail(std::string msg) { return std::unexpected(Error{std::move(msg), std::nullopt}); }

}  // namespace

std::vector<uint64_t> arena_layout(std::span<const size_t> sizes) {
  std::vector<uint64_t> offsets;
  uint64_t next = 0;
  for (size_t s : sizes) {
    offsets.push_back(next);
    next = align_up(next + s, kArenaAlignment);
  }
  return offsets;
}

std::string describe(const Error& e) {
  if (!e.fault) return e.message;
  const Fault& f = *e.fault;
  std::string s = e.message + " at pc " + hex(f.pc);
  if (f.lane) s += ", lane " + std::to_string(*f.lane);
  s += (f.kind == abi::FaultKind::StepLimit ? ", block " : ", address ") + hex(f.address);
  s += ", wave " + std::to_string(f.wave) + ", work-group (" + std::to_string(f.workgroup[0]) + ", " +
       std::to_string(f.workgroup[1]) + ", " + std::to_string(f.workgroup[2]) + ")";
  return s;
}

Executor::Executor(vi::gpu::Device& device)
    : dev_(device),
      alloc_(device.d3d(), vi::gpu::query_memory_architecture(device.d3d())),
      max_groupshared_(query_groupshared_limit(device.d3d())) {}

hlsl::EmitOptions Executor::emit_options(std::array<uint32_t, 3> workgroup_size) const {
  hlsl::EmitOptions o;
  o.workgroup_size = workgroup_size;
  o.max_groupshared_bytes = max_groupshared_;
  return o;
}

std::expected<Program, Error> Executor::load(const hlsl::Shader& shader, std::span<const uint8_t> dxil) const {
  Program p;
  p.shader = shader;
  ID3D12Device* d = dev_.d3d();
  HRESULT hr = d->CreateRootSignature(0, dxil.data(), dxil.size(), IID_PPV_ARGS(&p.root_signature));
  if (FAILED(hr)) return fail(shader.name + ": CreateRootSignature from the DXIL: " + vi::gpu::hr_string(hr));
  D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
  desc.pRootSignature = p.root_signature.Get();
  desc.CS = {dxil.data(), dxil.size()};
  hr = d->CreateComputePipelineState(&desc, IID_PPV_ARGS(&p.pso));
  if (FAILED(hr)) return fail(shader.name + ": CreateComputePipelineState: " + vi::gpu::hr_string(hr));
  p.pso->SetName(vi::to_wide("vi_gpu_xlat." + shader.name).c_str());
  return p;
}

std::expected<void, Error> Executor::run(const Program& p, std::array<uint32_t, 3> grid,
                                         std::span<const uint8_t> kernarg, std::span<const std::span<uint8_t>> buffers,
                                         uint32_t max_steps) const {
  for (uint32_t g : grid) {
    if (g == 0 || g > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION) {
      return fail(p.shader.name + ": grid dimension " + std::to_string(g) + " is outside 1.." +
                  std::to_string(D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION));
    }
  }
  std::vector<size_t> sizes;
  for (std::span<uint8_t> b : buffers) sizes.push_back(b.size());
  const std::vector<uint64_t> offsets = arena_layout(sizes);
  uint64_t end = 0;
  for (size_t i = 0; i < sizes.size(); ++i) end = std::max(end, offsets[i] + sizes[i]);
  const uint64_t arena_size = std::max<uint64_t>(align_up(end, 4), 4);
  const uint64_t kernarg_size = std::max<uint64_t>(align_up(kernarg.size(), 4), 4);
  // Byte-address offsets and the root constants are 32-bit.
  if (arena_size > 0xFFFFFFFFu || kernarg_size > 0xFFFFFFFFu) return fail(p.shader.name + ": arena above 4 GiB");

  // Initial arena image followed by the zeroed fault record, written once and sequentially (write-combined memory).
  std::vector<uint8_t> image(static_cast<size_t>(arena_size) + abi::kFaultBytes, 0);
  for (size_t i = 0; i < buffers.size(); ++i) {
    if (!buffers[i].empty()) std::memcpy(image.data() + offsets[i], buffers[i].data(), buffers[i].size());
  }
  std::vector<uint8_t> args(static_cast<size_t>(kernarg_size), 0);
  if (!kernarg.empty()) std::memcpy(args.data(), kernarg.data(), kernarg.size());

  using vi::gpu::BufferUsage;
  constexpr D3D12_RESOURCE_STATES kUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  try {
    vi::gpu::StreamingBuffer staging =
        alloc_.create_streaming_buffer(image.size(), D3D12_RESOURCE_FLAG_NONE, L"vi_gpu_xlat.staging");
    staging.write(0, std::as_bytes(std::span<const uint8_t>(image)));
    vi::gpu::StreamingBuffer kbuf = alloc_.create_streaming_buffer(args.size(), D3D12_RESOURCE_FLAG_NONE,
                                                                   L"vi_gpu_xlat.kernarg");
    kbuf.write(0, std::as_bytes(std::span<const uint8_t>(args)));
    constexpr D3D12_RESOURCE_FLAGS kUavFlag = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const vi::gpu::Buffer arena =
        alloc_.create_buffer(arena_size, BufferUsage::GpuOnly, kUavFlag, L"vi_gpu_xlat.arena");
    const vi::gpu::Buffer fault =
        alloc_.create_buffer(abi::kFaultBytes, BufferUsage::GpuOnly, kUavFlag, L"vi_gpu_xlat.fault");

    vi::gpu::CommandContext ctx(dev_.d3d(), D3D12_COMMAND_LIST_TYPE_DIRECT, L"vi_gpu_xlat.dispatch");
    staging.record_upload(ctx.list(), D3D12_RESOURCE_STATE_COPY_SOURCE);
    kbuf.record_upload(ctx.list(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    // Both targets start in COMMON: the copies promote them to COPY_DEST.
    ctx->CopyBufferRegion(arena.resource.Get(), 0, staging.gpu_resource(), 0, arena_size);
    ctx->CopyBufferRegion(fault.resource.Get(), 0, staging.gpu_resource(), arena_size, abi::kFaultBytes);
    vi::gpu::transition(ctx.list(), arena.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kUav);
    vi::gpu::transition(ctx.list(), fault.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kUav);

    uint32_t constants[abi::kNumConstants] = {};
    constants[abi::kArenaBaseLo] = static_cast<uint32_t>(kArenaBase);
    constants[abi::kArenaBaseHi] = static_cast<uint32_t>(kArenaBase >> 32);
    constants[abi::kArenaSize] = static_cast<uint32_t>(arena_size);
    constants[abi::kKernargBaseLo] = static_cast<uint32_t>(kKernargBase);
    constants[abi::kKernargBaseHi] = static_cast<uint32_t>(kKernargBase >> 32);
    constants[abi::kKernargSize] = static_cast<uint32_t>(kernarg_size);
    constants[abi::kMaxSteps] = max_steps;
    constants[abi::kZero] = 0;  // the salt of the loop-carried variables: must stay 0
    ctx->SetComputeRootSignature(p.root_signature.Get());
    ctx->SetPipelineState(p.pso.Get());
    ctx->SetComputeRoot32BitConstants(abi::kRootConstants, abi::kNumConstants, constants, 0);
    ctx->SetComputeRootShaderResourceView(abi::kRootKernarg, kbuf.gpu_va());
    ctx->SetComputeRootUnorderedAccessView(abi::kRootArena, arena.gpu_va);
    ctx->SetComputeRootUnorderedAccessView(abi::kRootFault, fault.gpu_va);
    ctx->Dispatch(grid[0], grid[1], grid[2]);
    dev_.queue().execute_and_wait(ctx);

    // Buffers decay to COMMON once the submission completes, so the readbacks need no UAV -> COPY_SOURCE barrier.
    const std::vector<std::byte> rec = vi::gpu::readback_buffer(dev_, fault.resource.Get(), 0, abi::kFaultBytes);
    uint32_t w[abi::kFaultWords];
    std::memcpy(w, rec.data(), sizeof w);
    if (w[0] != 0) {
      Fault f;
      f.kind = static_cast<abi::FaultKind>(w[0]);
      f.pc = w[1];
      if (w[2] != abi::kNoLane) f.lane = w[2];
      f.address = w[3] | (uint64_t{w[4]} << 32);
      f.wave = w[5];
      f.workgroup = {w[6], w[7], w[8]};
      return std::unexpected(Error{p.shader.name + ": " + abi::to_string(f.kind), f});
    }
    const std::vector<std::byte> out = vi::gpu::readback_buffer(dev_, arena.resource.Get(), 0, arena_size);
    for (size_t i = 0; i < buffers.size(); ++i) {
      if (!buffers[i].empty()) std::memcpy(buffers[i].data(), out.data() + offsets[i], buffers[i].size());
    }
    return {};
  } catch (const vi::gpu::GpuError& e) {
    std::string msg = p.shader.name + ": " + e.what();
    if (const HRESULT removed = dev_.removed_reason(); FAILED(removed)) {
      msg += " (device removed: " + vi::gpu::hr_string(removed) + ")";
    }
    return fail(std::move(msg));
  } catch (const std::exception& e) {
    return fail(p.shader.name + ": " + e.what());
  }
}

std::expected<void, Error> run_corpus(const Executor& ex, const Program& p, const ir::KernelInfo& info,
                                      const interp::CorpusKernel& ck, const interp::Dispatch& d,
                                      std::vector<std::vector<uint8_t>>& args) {
  if (p.shader.workgroup_size != d.workgroup_size) {
    return fail(p.shader.name + ": the program was emitted for another work-group size");
  }
  const auto& margs = *ck.args.as_array();
  if (args.size() != margs.size()) return fail(ck.name + ": argument count differs from the manifest");
  std::vector<size_t> buffer_args;
  std::vector<size_t> sizes;
  for (size_t i = 0; i < margs.size(); ++i) {
    const std::string* kind = margs[i].find("kind") != nullptr ? margs[i].find("kind")->as_string() : nullptr;
    if (kind != nullptr && *kind == "buffer") {
      buffer_args.push_back(i);
      sizes.push_back(args[i].size());
    }
  }
  const std::vector<uint64_t> offsets = arena_layout(sizes);

  // Explicit arguments in metadata order (hidden ones stay zero); buffers become their arena VAs.
  std::vector<std::vector<uint8_t>> values;
  size_t meta = 0;
  size_t next_buffer = 0;
  for (size_t i = 0; i < margs.size(); ++i) {
    while (meta < info.args.size() && info.args[meta].value_kind.starts_with("hidden_")) ++meta;
    const auto offset = margs[i].find("offset") != nullptr ? margs[i].find("offset")->as_uint64() : std::nullopt;
    if (meta >= info.args.size() || offset != info.args[meta].offset) {
      return fail(ck.name + ": manifest argument " + std::to_string(i) + " does not match the kernel metadata");
    }
    ++meta;
    if (next_buffer < buffer_args.size() && buffer_args[next_buffer] == i) {
      const uint64_t va = kArenaBase + offsets[next_buffer++];
      std::vector<uint8_t> b(8);
      std::memcpy(b.data(), &va, 8);
      values.push_back(std::move(b));
    } else {
      values.push_back(args[i]);
    }
  }
  auto kernarg = interp::build_kernarg(info, values);
  if (!kernarg) return fail(ck.name + ": " + kernarg.error());
  std::vector<std::span<uint8_t>> spans;
  for (size_t i : buffer_args) spans.emplace_back(args[i]);
  return ex.run(p, d.grid, *kernarg, spans);
}

}  // namespace vi::gpu_xlat::dispatch

#endif  // VI_GPU_XLAT_HAVE_GPU
