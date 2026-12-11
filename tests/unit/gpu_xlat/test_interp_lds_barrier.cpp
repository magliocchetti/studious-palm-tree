// test_interp_lds_barrier: k08 (work-group sum through LDS with s_barrier) matches its C++ reference for every
// manifest launch - 1, 2, 3 and 4 waves per work-group - and every seed. The EXEC trace (time-ordered on one
// thread) shows the cooperative scheduler honours each barrier: within a work-group, no wave runs code after
// barrier i before every wave has finished its code before barrier i.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "../../gpu_corpus/ref/k08_lds_reduce.h"
#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;
namespace gc = vi::gpu_corpus;

VI_TEST(interp_lds_barrier_k08_one_to_four_waves) {
  require_tables();
  auto corpus = interp::load_corpus(corpus_manifest());
  VI_REQUIRE(corpus.has_value());
  const auto it = std::find_if(corpus->begin(), corpus->end(), [](const auto& c) { return c.name == "k08_lds_reduce"; });
  VI_REQUIRE(it != corpus->end());
  const interp::CorpusKernel& ck = *it;
  auto co = code_object::parse(read_bytes(corpus_dir() / ck.object));
  VI_REQUIRE(co.has_value());
  auto k = ir::translate(*co, co->kernels[0]);
  VI_REQUIRE(k.has_value());
  VI_CHECK_EQ(k->info.group_segment_fixed_size, 512u);  // `local uint tmp[128]`

  std::vector<uint64_t> barriers;
  auto code = decode_stream(co->kernels[0].code, 0);
  VI_REQUIRE(code.has_value());
  for (const Instruction& in : *code) {
    if (std::string(in.name) == "S_BARRIER") barriers.push_back(in.pc);
  }
  VI_CHECK_EQ(barriers.size(), size_t{8});  // the initial store plus the 7-step tree (out/k08_lds_reduce.s)

  std::vector<interp::Dispatch> launches{ck.dispatch};
  launches.insert(launches.end(), ck.alt_dispatches.begin(), ck.alt_dispatches.end());
  std::set<uint32_t> waves_per_group;
  for (const interp::Dispatch& d : launches) {
    const uint32_t waves = (d.workgroup_size[0] + 31) / 32;
    waves_per_group.insert(waves);
    for (uint32_t seed : ck.seeds) {
      auto in = interp::corpus_inputs(ck, d, seed);
      VI_REQUIRE(in.has_value());
      std::vector<uint32_t> src((*in)[0].size() / 4), want((*in)[1].size() / 4);
      std::memcpy(src.data(), (*in)[0].data(), (*in)[0].size());
      std::memcpy(want.data(), (*in)[1].data(), (*in)[1].size());
      uint32_t n;
      std::memcpy(&n, (*in)[2].data(), 4);
      gc::ref_k08_lds_reduce({n, d.workgroup_size[0]}, src, want, {d.grid, d.workgroup_size});

      struct Event {
        uint32_t group;
        uint64_t pc;
      };
      std::vector<Event> events;
      interp::Options opt;
      opt.exec_trace = [&](const interp::ExecEvent& e) { events.push_back({e.workgroup, e.pc}); };
      auto got = *in;
      auto r = interp::run_corpus(*k, ck, d, got, opt);
      if (!r) std::fprintf(stderr, "    %s\n", r.error().message.c_str());
      VI_REQUIRE(r.has_value());
      std::vector<uint32_t> have(want.size());
      std::memcpy(have.data(), got[1].data(), got[1].size());
      for (size_t g = 0; g < want.size(); ++g) {
        if (want[g] != have[g]) {
          std::fprintf(stderr, "    %u waves, seed %u: out[%zu] want %u got %u\n", waves, seed, g, want[g], have[g]);
        }
      }
      VI_CHECK(want == have);

      // Barrier order per work-group: every event before barrier i precedes every event after it.
      for (uint32_t g = 0; g < d.grid[0]; ++g) {
        for (uint64_t b : barriers) {
          size_t last_before = 0, first_after = events.size();
          for (size_t i = 0; i < events.size(); ++i) {
            if (events[i].group != g) continue;
            if (events[i].pc < b) last_before = i;
            if (events[i].pc > b) first_after = std::min(first_after, i);
          }
          VI_CHECK(last_before < first_after);
        }
      }
    }
  }
  VI_CHECK((waves_per_group == std::set<uint32_t>{1, 2, 3, 4}));
  std::printf("    %zu launches x %zu seeds match; waves per group:", launches.size(), ck.seeds.size());
  for (uint32_t w : waves_per_group) std::printf(" %u", w);
  std::printf("\n");
}
