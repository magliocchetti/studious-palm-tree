// test_interp_oob: an access outside every mapped buffer stops the interpreter with an error that carries the
// faulting instruction's pc, the lane and the address. Corpus kernels are launched with deliberately short buffers,
// through the general API (Memory / build_kernarg / run) so the expected addresses are known.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"
#include "vi/runtime/job_system.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

struct Loaded {
  code_object::CodeObject co;
  ir::Kernel k;
};

Loaded load(const std::string& name) {
  const vi::json::Value manifest = corpus_manifest();
  for (const auto& mk : *manifest.find("kernels")->as_array()) {
    if (*mk.find("name")->as_string() != name) continue;
    auto co = code_object::parse(read_bytes(corpus_dir() / *mk.find("object")->find("path")->as_string()));
    VI_REQUIRE(co.has_value());
    auto k = ir::translate(*co, co->kernels[0]);
    VI_REQUIRE(k.has_value());
    return {std::move(*co), std::move(*k)};
  }
  VI_REQUIRE(false);
  return {};
}

std::vector<uint8_t> le(uint64_t v, size_t bytes) {
  std::vector<uint8_t> b(bytes);
  std::memcpy(b.data(), &v, bytes);
  return b;
}

std::string name_at(const Loaded& l, uint64_t pc) {
  const auto& code = l.co.kernels[0].code;
  VI_REQUIRE(pc < code.size());
  auto d = decode_one(std::span<const uint8_t>(code).subspan(pc), pc);
  VI_REQUIRE(d.has_value());
  return d->name;
}

void print(const interp::Error& e) {
  std::printf("    \"%s\" pc 0x%llx lane %u address 0x%llx group (%u,%u,%u) wave %u\n", e.message.c_str(),
              static_cast<unsigned long long>(e.pc), e.lane.value_or(~0u),
              static_cast<unsigned long long>(e.address.value_or(0)), e.workgroup[0], e.workgroup[1], e.workgroup[2],
              e.wave);
}

}  // namespace

VI_TEST(interp_oob_store_reports_pc_lane_address) {
  require_tables();
  const Loaded l = load("k00_fill_u32");
  // k00 stores `value` to out[gid] for gid < n = 300 in 64-wide groups. With out holding only 100 elements, the
  // first fault is gid 100: work-group 1, wave 1 (local ids 96..127), lane 4, at out + 400.
  std::vector<uint8_t> out(100 * 4, 0);
  interp::Memory mem;
  const uint64_t out_va = mem.map(out);
  const std::vector<std::vector<uint8_t>> args = {le(out_va, 8), le(0xC0FFEE11u, 4), le(300, 4), le(64, 4)};
  auto ka = interp::build_kernarg(l.k.info, args);
  VI_REQUIRE(ka.has_value());
  const uint64_t ka_va = mem.map(*ka);
  auto r = interp::run(l.k, {.grid = {5, 1, 1}, .workgroup_size = {64, 1, 1}}, mem, ka_va);
  VI_REQUIRE(!r.has_value());
  print(r.error());
  VI_CHECK_EQ(name_at(l, r.error().pc), std::string("GLOBAL_STORE_DWORD"));
  VI_CHECK(r.error().lane == 4u);
  VI_CHECK(r.error().address == out_va + 400);
  VI_CHECK((r.error().workgroup == std::array<uint32_t, 3>{1, 0, 0}));
  VI_CHECK_EQ(r.error().wave, 1u);
  // Every in-bounds element before the fault was written.
  for (size_t i = 0; i < 100; ++i) {
    uint32_t v;
    std::memcpy(&v, out.data() + i * 4, 4);
    VI_CHECK_EQ(v, 0xC0FFEE11u);
  }
  // Work-groups 1..4 all fault; run in parallel, the reported error is still the lowest work-group's.
  vi::runtime::JobSystemConfig cfg;
  cfg.performance_workers = 8;
  cfg.reserve_main_core = false;
  cfg.apply_thread_policies = false;
  vi::runtime::JobSystem jobs(cfg);
  interp::Options opt;
  opt.jobs = &jobs;
  auto p = interp::run(l.k, {.grid = {5, 1, 1}, .workgroup_size = {64, 1, 1}}, mem, ka_va, opt);
  VI_REQUIRE(!p.has_value());
  VI_CHECK(p.error().pc == r.error().pc && p.error().lane == r.error().lane && p.error().address == r.error().address);
  VI_CHECK(p.error().workgroup == r.error().workgroup && p.error().wave == r.error().wave);
}

VI_TEST(interp_oob_load_reports_pc_lane_address) {
  require_tables();
  const Loaded l = load("k01_vec_add_i32");
  // c[gid] = a[gid] + b[gid] for gid < 1000: with `a` holding 10 elements the first fault is lane 10 of work-group 0.
  std::vector<uint8_t> a(10 * 4, 0), b(1000 * 4, 0), c(1024 * 4, 0);
  interp::Memory mem;
  const uint64_t a_va = mem.map(a), b_va = mem.map(b), c_va = mem.map(c);
  auto ka = interp::build_kernarg(l.k.info, std::vector<std::vector<uint8_t>>{le(a_va, 8), le(b_va, 8), le(c_va, 8),
                                                                              le(1000, 4), le(64, 4)});
  VI_REQUIRE(ka.has_value());
  auto r = interp::run(l.k, {.grid = {16, 1, 1}, .workgroup_size = {64, 1, 1}}, mem, mem.map(*ka));
  VI_REQUIRE(!r.has_value());
  print(r.error());
  VI_CHECK_EQ(name_at(l, r.error().pc), std::string("GLOBAL_LOAD_DWORD"));
  VI_CHECK(r.error().lane == 10u);
  VI_CHECK(r.error().address == a_va + 40);
  VI_CHECK((r.error().workgroup == std::array<uint32_t, 3>{0, 0, 0}));
}

VI_TEST(interp_oob_refuses_bad_launches) {
  require_tables();
  const Loaded l = load("k00_fill_u32");
  interp::Memory mem;
  // Kernarg pointer into nothing.
  auto r = interp::run(l.k, {.grid = {1, 1, 1}, .workgroup_size = {64, 1, 1}}, mem, uint64_t{1} << 40);
  VI_REQUIRE(!r.has_value());
  VI_CHECK(r.error().message.find("kernarg") != std::string::npos);
  // Wrong argument size and count.
  VI_CHECK(!interp::build_kernarg(l.k.info, std::vector<std::vector<uint8_t>>{le(0, 4), le(0, 4), le(0, 4), le(0, 4)}));
  VI_CHECK(!interp::build_kernarg(l.k.info, std::vector<std::vector<uint8_t>>{le(0, 8), le(0, 4)}));
  // Work-group larger than the kernel's .max_flat_workgroup_size (256).
  std::vector<uint8_t> ka(32, 0);
  r = interp::run(l.k, {.grid = {1, 1, 1}, .workgroup_size = {512, 1, 1}}, mem, mem.map(ka));
  VI_CHECK(!r.has_value());
}
