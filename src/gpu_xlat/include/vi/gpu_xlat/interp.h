#pragma once
// Wave32 CPU interpreter over the B2 IR (vi/gpu_xlat/ir.h): the semantic reference the HLSL backend is checked
// against.
//
//   interp::Memory mem;
//   uint64_t out_va = mem.map(out_bytes);              // caller-owned host buffers at synthetic VAs
//   auto ka = interp::build_kernarg(k.info, args);     // one little-endian byte vector per explicit argument
//   auto r = interp::run(k, {.grid = {5, 1, 1}, .workgroup_size = {64, 1, 1}}, mem, mem.map(*ka));
//
//   // or, for a corpus kernel: inputs from the manifest generators, then run_corpus(k, ck, ck.dispatch, inputs)
//
// Model: the grid is split into work-groups and each work-group into waves of 32 consecutive flattened local ids
// (x fastest). The waves of a group run as cooperative steppers, round-robin until s_barrier or s_endpgm, sharing
// one LDS array of group_segment_fixed_size bytes; a barrier waits only for waves that have not ended (ISA guide
// S_BARRIER, §12.5, p.125). Every memory operation completes before the next IR instruction, so s_waitcnt has
// nothing to wait for. Work-groups run in parallel on a vi::runtime::JobSystem when one is given; output is
// deterministic because work-groups write disjoint data or use order-independent atomics, and the reported error is
// the one of the lowest-numbered failing work-group.
//
// Global and scalar accesses outside every mapped buffer, misaligned atomics and LDS accesses that are misaligned or
// outside the group segment are errors carrying pc, lane (none for scalar loads) and address. That is stricter than
// the hardware, which drops out-of-range LDS writes, reads zero (ISA guide §9.6, p.88) and reports no violation for
// scalar data (§3.11, p.22): a translated shader must not depend on either.
#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "vi/core/json.h"
#include "vi/gpu_xlat/ir.h"

namespace vi::runtime {
class JobSystem;
}

namespace vi::gpu_xlat::interp {

struct Error {
  std::string message;
  uint64_t pc = 0;
  std::optional<uint32_t> lane;
  std::optional<uint64_t> address;
  std::array<uint32_t, 3> workgroup{};
  uint32_t wave = 0;
};

// Host buffers mapped at synthetic, 64 KiB-aligned virtual addresses with unmapped gaps between them, so an access
// just past one buffer never lands in the next.
class Memory {
 public:
  // The storage must stay alive and unmoved while run() uses it.
  uint64_t map(std::span<uint8_t> bytes);
  // Host pointer for [va, va + size) when the range lies inside one mapped buffer.
  uint8_t* find(uint64_t va, uint64_t size) const;

 private:
  struct Region {
    uint64_t va;
    std::span<uint8_t> bytes;
  };
  std::vector<Region> regions_;  // ascending va
  uint64_t next_va_ = uint64_t{1} << 32;
};

struct Dispatch {
  std::array<uint32_t, 3> grid{1, 1, 1};            // work-groups per dimension
  std::array<uint32_t, 3> workgroup_size{1, 1, 1};
};

struct ExecEvent {
  uint32_t workgroup = 0;  // linear work-group index (x fastest)
  uint32_t wave = 0;
  uint64_t pc = 0;
  uint32_t exec = 0;
};

struct Options {
  vi::runtime::JobSystem* jobs = nullptr;    // nullptr: work-groups run one after another on the caller's thread
  uint64_t max_steps_per_wave = uint64_t{1} << 24;  // IR instructions; guards against non-terminating kernels
  // Called with the EXEC operand of every predicated / cross-lane / memory operation (serialised by the caller's
  // choice of `jobs`: pass nullptr for a race-free trace).
  std::function<void(const ExecEvent&)> exec_trace;
};

// Kernarg segment: zero-filled (hidden code-object-v5 arguments included), explicit arguments copied to their
// metadata offsets. `explicit_args` holds one entry per non-hidden metadata argument, of exactly its size.
// The segment is zero-padded to a multiple of kKernargPadding bytes: compilers widen kernarg loads past
// KERNARG_SIZE (corpus k00 reads 16 bytes at offset 8 of its 20-byte segment with one s_load_dwordx4), which the
// runtime's larger kernarg allocation makes harmless on hardware; the padding amount is this interpreter's choice.
inline constexpr size_t kKernargPadding = 64;
std::expected<std::vector<uint8_t>, std::string> build_kernarg(const ir::KernelInfo& info,
                                                               std::span<const std::vector<uint8_t>> explicit_args);

std::expected<void, Error> run(const ir::Kernel& k, const Dispatch& d, const Memory& mem, uint64_t kernarg_va,
                               const Options& options = {});

// ---- the gfx1030 corpus (tests/gpu_corpus/out/manifest.json, schema vi.gpu_corpus.manifest/1)
struct CorpusKernel {
  std::string name;
  std::string object;                    // code object path, relative to the corpus directory
  Dispatch dispatch;                     // manifest workgroup_size + grid
  std::vector<Dispatch> alt_dispatches;  // manifest alt_launches
  uint32_t ulp_budget = 0;
  std::vector<uint32_t> seeds;
  vi::json::Value args;                  // manifest "args" (buffer / scalar / struct entries)
};

std::expected<std::vector<CorpusKernel>, std::string> load_corpus(const vi::json::Value& manifest);

// Initial bytes of every argument for `seed`: buffers from their generator (corpus_spec.json "generators":
// splitmix64 streams, state (seed << 32) | arg_index), scalars and structs little-endian with "wg.x" / "wg.y"
// resolved against `d`.
std::expected<std::vector<std::vector<uint8_t>>, std::string> corpus_inputs(const CorpusKernel& ck, const Dispatch& d,
                                                                            uint32_t seed);

// Maps every buffer argument of `args` (from corpus_inputs), builds the kernarg segment and runs the kernel; the
// buffers hold the final memory contents afterwards.
std::expected<void, Error> run_corpus(const ir::Kernel& k, const CorpusKernel& ck, const Dispatch& d,
                                      std::vector<std::vector<uint8_t>>& args, const Options& options = {});

}  // namespace vi::gpu_xlat::interp
