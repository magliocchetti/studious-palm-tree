#pragma once
// Track B2 backend (b2_backend): B2 IR (vi/gpu_xlat/ir.h) -> one HLSL compute shader per kernel -> DXIL.
//
//   auto sh = vi::gpu_xlat::hlsl::translate(co, co.kernels[0], {.workgroup_size = {64, 1, 1}});
//   auto dxil = vi::gpu_xlat::hlsl::compile(*sh);       // pinned DXC (dxcompiler.dll next to the executable)
//   // run it with vi/gpu_xlat/dispatch.h
//
// Shader shape (the IR execution model of ir.h, one RDNA2 wave32 = one host wave):
//   * [WaveSize(32)] always: the Arc 140V reports WaveLaneCountMin/Max 16/32 (config/hardware_profile.json:1066-1067),
//     and ballot / readlane / bpermute results depend on the wave width.
//   * [numthreads(round_up(wg_x * wg_y * wg_z, 32), 1, 1)]. D3D defines no mapping from SV_GroupIndex to waves
//     (microsoft/hlsl-specs proposals/0048-group-wave-index.md:30-38), so every wave takes its index from a
//     groupshared counter (the emulation of :301-317) and lane L of wave W is RDNA2 work-item W * 32 + L, x fastest:
//     exactly the hardware's wave composition, whatever the D3D thread layout. Padding lanes are not in the launch
//     EXEC. (The design's [numthreads(round_up(wg_x, 32), wg_y, wg_z)] pads every row, so for wg_x < 32 a host wave
//     would no longer hold 32 consecutive work-items.)
//   * Every IR value is one local (uint, or uint64_t for I64; f32 / f16 values are their bits), never an array.
//     Control flow is the machine CFG run by a wave-uniform block counter: while (true) switch
//     (WaveReadLaneFirst(pc)). Phis are copies on the CFG edges. Lane-predicated work tests (exec >> lane) & 1.
//   * Values that live across dispatcher iterations are loop-carried variables, and every value the dispatcher writes
//     to one is XORed with a salt of its own, (vi_zero & (0x80000000 | n)), where vi_zero is a root constant that is
//     always 0. The salt changes nothing at run time; it keeps two loop-carried variables from receiving the same
//     computed SSA value inside the dispatcher, which the Intel driver compiler (UMD 32.0.101.8860) miscompiles: with
//     DXC -O1/-O2/-O3, or -Od/-O0 under GPU-based validation, the copy `v55 = v49` of corpus k07 made the two
//     variables share storage, so the loop-invariant input was overwritten by the accumulator (the DXIL itself keeps
//     them apart; measured 2026-12-11, see dxc_compile.cpp). EmitOptions::salt_loop_carried = false reproduces it.
//     Not covered, and so far harmless (every corpus kernel passes at -O3): the zero initialisers of all loop-carried
//     variables and the scheduler's own state (vi_block, vi_state, ...) are unsalted shared constants. The salts are a
//     measured workaround for the pattern above, not a proof that the driver fault has no other trigger.
//   * Global memory is one RWByteAddressBuffer arena at a synthetic 64-bit base (offset = va - base); the kernarg
//     segment is a ByteAddressBuffer at its own synthetic base; both bases come from root constants. Root
//     descriptors carry no size, so every access is bounds-checked in the shader against the whole arena (the
//     alignment padding between buffers is in bounds, unlike the interpreter's unmapped gaps); a violation is recorded
//     in a fault UAV (first one wins) and the access is dropped (loads return 0), never performed.
//   * LDS is a groupshared uint array of group_segment_fixed_size bytes, zeroed at launch for determinism.
//   * Barriers. A GROUP_SYNC barrier must execute in control flow that is uniform across the whole thread group
//     (microsoft/DirectX-Specs d3d/WorkGraphs.md:4433; AllMemoryBarrierWithGroupSync = Barrier(ALL_MEMORY,
//     DEVICE_SCOPE | GROUP_SYNC), :4499-4501; learn.microsoft.com AllMemoryBarrierWithGroupSync, Remarks), while
//     RDNA2's s_barrier waits for the waves of the group that have not ended, at whichever s_barrier each one
//     reaches (ir.h Op::Barrier). So no barrier is ever emitted inside the dispatcher: a wave that reaches s_barrier
//     records where to resume and leaves the dispatcher, and the shader's outer loop - run by every thread of the
//     group, ended waves included - is the only place with a barrier, one AllMemoryBarrierWithGroupSync() per
//     scheduling phase. Each live wave reports its state into a groupshared slot (three slots in rotation, so a slot
//     is read between two syncs and cleared one phase before it is written again); after the sync every thread reads
//     the same slot, so the decisions are group-uniform: no live wave -> the group returns; no wave at an LDS sync
//     point -> the waves waiting at s_barrier are released. Termination: a phase runs at least one wave, and every
//     run costs it a step of its kMaxSteps budget (a step-limit fault ends the wave, never the group).
//   * LDS sync points. D3D's shader memory model is relaxed (DirectX-Specs WorkGraphs.md:4417) and its only
//     synchronisation scopes are the group and the device (:4429-4431): no wave scope. So a lane is not guaranteed
//     to see a groupshared write of another lane of its own wave, or to read before that lane's later write, without
//     a group sync - yet RDNA2 runs a wave's LDS instructions in order and the interpreter models that. Wherever a
//     wave could access LDS after an LDS store, or store after an LDS load, with no s_barrier in between on some
//     path (read-after-write, write-after-read, write-after-write between lanes), the emitter inserts a sync point:
//     the wave leaves the dispatcher as at s_barrier, but its sync does not wait for other waves' s_barrier and does
//     not release them (Shader::sync_points counts them). Only the order between instructions is covered; lanes of
//     one instruction that store to the same bytes land in the device's order (the interpreter's is lane order).
//     Global memory gets no sync points: a lane that reads or overwrites arena bytes another lane of its own wave
//     wrote (or read) by an earlier instruction, with no s_barrier in between, relies on the device keeping one
//     wave's UAV accesses in instruction order, which the same relaxed model does not promise (not handled, not
//     tested; the interpreter completes every access in instruction order).
//   * Float operations follow the descriptor's float mode exactly where HLSL leaves room: denormal flushing is
//     explicit, min/max follow the ISA pseudo-code bit for bit, f16 conversions and u32->f32 are integer code or
//     exactly rounded, and the fused f32 FMA is computed in binary64 with a round-to-odd sum (exact; see the
//     emitted vi_fma). DXC runs with -Gis (IEEE strictness: no contraction or reassociation). D3D does not fix the
//     bits of a NaN result (learn.microsoft.com, "Floating-point rules (Direct3D 11)": "the exact bit pattern of the
//     NaN is not required to stay the same"), so the emitted helpers compute NaN results by the B2 NaN rule of ir.h.
//
// Refused explicitly (Error names the construct): everything ir::translate refuses (indirect control flow, opcodes
// without semantics, scratch, wave64, ...), 64-bit LDS atomics (AtomicInt64OnGroupSharedSupported = false,
// config/hardware_profile.json:1127), LDS beyond EmitOptions::max_groupshared_bytes, and work-groups the kernel or
// D3D12 cannot launch.
#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "vi/gpu_xlat/code_object.h"
#include "vi/gpu_xlat/ir.h"

namespace vi::gpu_xlat::hlsl {

// Root signature and fault record shared by the emitted HLSL and dispatch.h. The root signature is embedded in the
// shader ([RootSignature]); its text is kRootSignature.
namespace abi {
inline constexpr char kRootSignature[] = "RootConstants(num32BitConstants=8, b0), SRV(t0), UAV(u0), UAV(u1)";
inline constexpr uint32_t kRootConstants = 0;  // b0: Constant below
inline constexpr uint32_t kRootKernarg = 1;    // t0: kernarg segment (ByteAddressBuffer)
inline constexpr uint32_t kRootArena = 2;      // u0: global memory arena (RWByteAddressBuffer)
inline constexpr uint32_t kRootFault = 3;      // u1: fault record (RWByteAddressBuffer, kFaultBytes)
// kZero must be 0: it salts the loop-carried variables (shader shape notes above); the compiler cannot fold it.
enum Constant : uint32_t {
  kArenaBaseLo, kArenaBaseHi, kArenaSize, kKernargBaseLo, kKernargBaseHi, kKernargSize, kMaxSteps, kZero,
  kNumConstants
};

// Fault record, 32-bit words: 0 kind (0 = none; the first fault wins), 1 pc (low 32 bits), 2 lane (kNoLane for
// wave-level faults), 3/4 address low/high (StepLimit: the block index), 5 wave, 6..8 work-group id x/y/z.
enum class FaultKind : uint32_t {
  None = 0,
  GlobalOutOfBounds = 1,  // global load / store / atomic outside the arena
  ScalarOutOfBounds = 2,  // scalar load outside the kernarg segment and the arena
  MisalignedAtomic = 3,
  LdsMisaligned = 4,
  LdsOutOfBounds = 5,
  StepLimit = 6,          // a wave ran more dispatcher steps than kMaxSteps (a non-terminating kernel); it ends
  PartialWave = 7,        // WaveGetLaneCount() != 32 or a wave with inactive lanes: the wave model does not hold
};
inline constexpr uint32_t kFaultWords = 9;
inline constexpr uint32_t kFaultBytes = 64;
inline constexpr uint32_t kNoLane = 0xFFFFFFFFu;
const char* to_string(FaultKind k);
}  // namespace abi

// D3D12 limits (Agility d3d12.h:995 D3D12_CS_THREAD_GROUP_MAX_THREADS_PER_GROUP; :971 D3D12_CS_TGSM_REGISTER_COUNT =
// 8192 32-bit registers, the groupshared limit without [GroupSharedLimit], hlsl-specs 0049:112-114).
inline constexpr uint32_t kMaxThreadsPerGroup = 1024;
inline constexpr uint32_t kDefaultGroupSharedBytes = 8192 * 4;
// Groupshared bytes besides the kernel's LDS: the wave counter and the three scheduler slots.
inline constexpr uint32_t kGroupSharedOverheadBytes = 16;

// ds_bpermute_b32: WaveReadLaneAt with the per-lane source index, or 32 reads at uniform indices (each defined
// for any wave, at 32x the cost). test_gpu_wave_ops runs both on the device.
enum class BpermuteLowering : uint8_t { ReadLaneAt, UniformLoop };
const char* to_string(BpermuteLowering b);

struct EmitOptions {
  // Launch work-group size: numthreads is a compile-time constant, so a shader serves one work-group size.
  std::array<uint32_t, 3> workgroup_size{64, 1, 1};
  // Groupshared budget (LDS + the wave counter). Above kDefaultGroupSharedBytes the shader needs cs_6_10 and
  // [GroupSharedLimit]; pass the device's MaxGroupSharedMemoryPerGroupCS (dispatch::Executor does) to allow it.
  uint32_t max_groupshared_bytes = kDefaultGroupSharedBytes;
  BpermuteLowering bpermute = BpermuteLowering::ReadLaneAt;
  // false only to reproduce the driver fault the salts avoid (shader shape notes; vi_gpu_xlat --no-salt).
  bool salt_loop_carried = true;
};

struct Shader {
  std::string name;     // kernel name
  std::string source;   // HLSL; entry point "main"
  std::string profile;  // "cs_6_6", or "cs_6_10" when [GroupSharedLimit] is needed
  std::string denorm;   // DXC -denorm: "preserve", or "ftz" when the descriptor flushes f32 inputs and outputs
  std::string optimization = "-O3";  // DXC optimisation flag (dxc_arguments); vi_gpu_xlat --dxc-opt overrides it
  std::array<uint32_t, 3> workgroup_size{};
  uint32_t threads = 0;            // numthreads x
  uint32_t groupshared_bytes = 0;  // LDS + kGroupSharedOverheadBytes
  uint32_t barrier_points = 0;     // s_barrier instructions (each resumes in its own dispatcher case)
  uint32_t sync_points = 0;        // LDS sync points inserted between LDS accesses of one wave (shader shape notes)
  bool uses_bpermute = false;
  BpermuteLowering bpermute = BpermuteLowering::ReadLaneAt;
};

struct Error {
  std::string message;
  uint64_t pc = 0;
};

// Machine-code refusals the IR does not see (64-bit LDS atomics), checked before translation.
std::expected<void, Error> check_translatable(const code_object::Kernel& k);

// Deterministic: the same kernel and options give byte-identical HLSL.
std::expected<Shader, Error> emit(const ir::Kernel& k, const EmitOptions& options = {});

// check_translatable + ir::translate + emit.
std::expected<Shader, Error> translate(const code_object::CodeObject& co, const code_object::Kernel& k,
                                       const EmitOptions& options = {});

// DXC arguments for the shader: -T <profile> -E main -HV 2021 <Shader::optimization, -O3> -Gis -WX -denorm <mode> -Zi
// -Qembed_debug (dxc_compile.cpp has the measurements behind -O3).
std::vector<std::wstring> dxc_arguments(const Shader& s);

// Compiles with IDxcCompiler3 from the pinned dxcompiler.dll beside the executable (vi_copy_runtime_dlls deploys it
// with dxil.dll, which signs the container). Returns the DXIL container, root signature included.
std::expected<std::vector<uint8_t>, std::string> compile(const Shader& s);

}  // namespace vi::gpu_xlat::hlsl
