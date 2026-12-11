// test_hlsl_scheduler: the shape of the emitted shader that makes barriers and LDS traffic well defined in D3D
// (hlsl_emitter.h, "Barriers", "LDS sync points" and the salts), checked on the text - no DXC, no device:
//   * the only GROUP_SYNC barriers are the launch barrier and the one scheduler barrier, both outside the dispatcher,
//     and the only return is the scheduler's group-uniform one: s_barrier, s_endpgm and the step limit set the
//     wave's state and leave the dispatcher instead;
//   * s_barrier and LDS sync points split blocks where the hazard analysis says (synthetic kernels of sync_kernels.h
//     and corpus k08_lds_reduce);
//   * every write to a loop-carried variable inside the dispatcher is salted, and none is with salting turned off;
//   * all synthetic kernels verify and run on the interpreter as their comments say.
#include <algorithm>
#include <cstdio>
#include <regex>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "sync_kernels.h"
#include "vi/gpu_xlat/hlsl_emitter.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

size_t count(const std::string& s, const std::string& what) {
  size_t n = 0;
  for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + what.size())) ++n;
  return n;
}

std::string main_of(const hlsl::Shader& sh) {
  const size_t at = sh.source.find("void main(");
  VI_REQUIRE(at != std::string::npos);
  return sh.source.substr(at);
}

// The structural rules every emitted shader must follow.
void check_shape(const hlsl::Shader& sh) {
  const std::string m = main_of(sh);
  VI_CHECK_EQ(count(sh.source, "WithGroupSync("), size_t{2});
  VI_CHECK_EQ(count(m, "GroupMemoryBarrierWithGroupSync();"), size_t{1});  // launch: wave counter, slots, LDS zeroed
  VI_CHECK_EQ(count(m, "AllMemoryBarrierWithGroupSync();"), size_t{1});    // the scheduler's
  const size_t dispatcher = m.find("switch (WaveReadLaneFirst(vi_block))");
  const size_t scheduler = m.find("AllMemoryBarrierWithGroupSync();");
  VI_REQUIRE(dispatcher != std::string::npos && scheduler != std::string::npos);
  VI_CHECK(dispatcher < scheduler);
  VI_CHECK_EQ(count(m, "return;"), size_t{1});
  VI_CHECK(m.find("if ((vi_phase_state & 1u) == 0u) return;") != std::string::npos);
  VI_CHECK_EQ(count(m, "vi_state = VI_AT_BARRIER;"), size_t{sh.barrier_points});
  VI_CHECK_EQ(count(m, "vi_state = VI_AT_SYNC;"), size_t{sh.sync_points});
}

// Inside main, every assignment to a function-scope value v<N> carries that value's salt.
void check_salts(const hlsl::Shader& sh, bool salted) {
  const std::string m = main_of(sh);
  const std::regex assign(R"(^\s+(v\d+) = (.*);$)");
  size_t writes = 0, ok = 0;
  size_t pos = 0;
  while (pos < m.size()) {
    const size_t nl = m.find('\n', pos);
    const std::string line = m.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    pos = nl == std::string::npos ? m.size() : nl + 1;
    std::smatch g;
    if (!std::regex_match(line, g, assign)) continue;
    ++writes;
    const std::string salt = "VI_SALT(" + g[1].str().substr(1) + "u)";
    ok += salted ? line.find(salt) != std::string::npos : line.find("VI_SALT") == std::string::npos;
  }
  VI_CHECK(writes > 0);
  VI_CHECK_EQ(ok, writes);
  VI_CHECK_EQ(sh.source.find("VI_SALT") != std::string::npos, salted);
}

hlsl::Shader emit(const ir::Kernel& k, uint32_t width, bool salt = true) {
  const auto verified = ir::verify(k);
  if (!verified) std::fprintf(stderr, "    %s: verify: %s\n", k.info.name.c_str(), verified.error().c_str());
  VI_REQUIRE(verified.has_value());
  hlsl::EmitOptions o;
  o.workgroup_size = {width, 1, 1};
  o.salt_loop_carried = salt;
  auto sh = hlsl::emit(k, o);
  if (!sh) std::fprintf(stderr, "    %s\n", sh.error().message.c_str());
  VI_REQUIRE(sh.has_value());
  return std::move(*sh);
}

// Interpreter run: `per_item` output dwords per work-item; returns the output or the error message.
std::expected<std::vector<uint32_t>, std::string> interpret(const ir::Kernel& k, uint32_t width, uint32_t groups,
                                                            uint32_t keep, uint32_t iters, uint32_t per_item) {
  std::vector<uint8_t> out(size_t{groups} * width * per_item * 4, 0);
  interp::Memory mem;
  const uint64_t out_va = mem.map(out);
  std::vector<uint8_t> args = sync_kernarg(out_va, keep, iters, width);
  interp::Options opt;
  opt.max_steps_per_wave = 1u << 16;
  auto r = interp::run(k, {.grid = {groups, 1, 1}, .workgroup_size = {width, 1, 1}}, mem, mem.map(args), opt);
  if (!r) return std::unexpected(r.error().message);
  std::vector<uint32_t> v(out.size() / 4);
  std::memcpy(v.data(), out.data(), out.size());
  return v;
}

}  // namespace

VI_TEST(hlsl_scheduler_early_end) {
  const ir::Kernel k = early_end_kernel();
  const hlsl::Shader sh = emit(k, 96);
  VI_CHECK_EQ(sh.barrier_points, 3u);
  VI_CHECK_EQ(sh.sync_points, 0u);  // every LDS access pair is separated by an s_barrier
  VI_CHECK_EQ(sh.groupshared_bytes, 512u + hlsl::kGroupSharedOverheadBytes);
  check_shape(sh);
  check_salts(sh, true);
  // keep = 40 of 96: wave 0 continues, wave 1 with 8 working lanes, wave 2 ends before the first barrier.
  auto out = interpret(k, 96, 2, 40, 3, 1);
  if (!out) std::fprintf(stderr, "    %s\n", out.error().c_str());
  VI_REQUIRE(out.has_value());
  // Closed form of the 3 rounds for group 1, lane 39 (reads lane 0's slot): checks the kernel does what it says.
  std::vector<uint32_t> slot(40);
  for (uint32_t l = 0; l < 40; ++l) slot[l] = 1000 + l;
  for (uint32_t i = 0; i < 3; ++i) {
    std::vector<uint32_t> next(40);
    for (uint32_t l = 0; l < 40; ++l) next[l] = ((slot[l] * 3) ^ slot[(l + 1) % 40]) + i;
    slot = next;
  }
  VI_CHECK_EQ((*out)[96 + 39], slot[39]);
  VI_CHECK_EQ((*out)[96 + 40], 0u);  // idle lane: nothing stored
}

VI_TEST(hlsl_scheduler_split_barriers) {
  const ir::Kernel k = split_barrier_kernel();
  const hlsl::Shader sh = emit(k, 64);
  VI_CHECK_EQ(sh.barrier_points, 2u);
  VI_CHECK_EQ(sh.sync_points, 0u);
  check_shape(sh);
  auto out = interpret(k, 64, 1, 0, 0, 1);
  VI_REQUIRE(out.has_value());
  VI_CHECK_EQ((*out)[0], 32u * 13u + 5u);  // lane 0 reads wave 1's slot 32
  VI_CHECK_EQ((*out)[32], 0u * 7u + 1u);   // lane 32 reads wave 0's slot 0
}

VI_TEST(hlsl_scheduler_lds_sync_points) {
  const ir::Kernel k = lds_sync_kernel();
  const hlsl::Shader sh = emit(k, 64);
  VI_CHECK_EQ(sh.barrier_points, 0u);
  VI_CHECK_EQ(sh.sync_points, 6u);  // 3 in the entry block, 2 in the loop, 1 in the exit block (sync_kernels.h)
  check_shape(sh);
  check_salts(sh, true);
  auto out = interpret(k, 64, 1, 0, 2, 3);
  VI_REQUIRE(out.has_value());
  auto v0 = [](uint32_t l) { return l * 31u; };  // group 0
  VI_CHECK_EQ((*out)[5 * 3 + 0], v0(4));         // lane 5 read lane 4's first value
  VI_CHECK_EQ((*out)[5 * 3 + 1], v0(7 ^ 1) + 100);  // lane 5 read lane 7's rewritten slot (lane 7 took lane 6's)
}

VI_TEST(hlsl_scheduler_spin_kernels_hit_the_interpreter_step_limit) {
  for (const ir::Kernel& k : {barrier_spin_kernel(), wave_spin_kernel()}) {
    const hlsl::Shader sh = emit(k, 64);
    check_shape(sh);
    auto out = interpret(k, 64, 1, 0, 0, 1);
    VI_REQUIRE(!out.has_value());
    VI_CHECK(out.error().find("step limit") != std::string::npos);
  }
}

VI_TEST(hlsl_scheduler_k08_and_salt_switch) {
  require_tables();
  auto corpus = interp::load_corpus(corpus_manifest());
  VI_REQUIRE(corpus.has_value());
  const auto ck =
      std::find_if(corpus->begin(), corpus->end(), [](const auto& c) { return c.name == "k08_lds_reduce"; });
  VI_REQUIRE(ck != corpus->end());
  auto co = code_object::parse(read_bytes(corpus_dir() / ck->object));
  VI_REQUIRE(co.has_value());
  auto k = ir::translate(*co, co->kernels[0]);
  VI_REQUIRE(k.has_value());
  for (const bool salt : {true, false}) {
    const hlsl::Shader sh = emit(*k, 64, salt);
    // 8 s_barriers (test_interp_lds_barrier); each tree step reads two slots and then writes one with no s_barrier
    // in between (write after read: 7 sync points); the final read after the last s_barrier needs none.
    VI_CHECK_EQ(sh.barrier_points, 8u);
    VI_CHECK_EQ(sh.sync_points, 7u);
    check_shape(sh);
    check_salts(sh, salt);
    std::printf("    k08_lds_reduce: %u s_barrier(s), %u LDS sync point(s), salts %s\n", sh.barrier_points,
                sh.sync_points, salt ? "on" : "off");
  }
}
