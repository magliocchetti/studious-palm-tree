// test_interp_determinism: running the work-groups serially, on a JobSystem with 1 worker and with 8 workers
// gives byte-identical memory for every corpus kernel (work-groups write disjoint data or use order-independent
// atomics; k09's global histogram exercises the atomics under real concurrency).
#include <cstdio>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"
#include "vi/runtime/job_system.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

vi::runtime::JobSystemConfig workers(int n) {
  vi::runtime::JobSystemConfig cfg;
  cfg.performance_workers = n;
  cfg.background_workers = 1;
  cfg.reserve_main_core = false;
  cfg.apply_thread_policies = false;  // test threads: no CPU-set / QoS changes
  return cfg;
}

}  // namespace

VI_TEST(interp_determinism_serial_1_and_8_workers) {
  require_tables();
  auto corpus = interp::load_corpus(corpus_manifest());
  VI_REQUIRE(corpus.has_value());
  vi::runtime::JobSystem one(workers(1));
  vi::runtime::JobSystem eight(workers(8));
  VI_CHECK_EQ(eight.performance_worker_count(), size_t{8});
  for (const interp::CorpusKernel& ck : *corpus) {
    auto co = code_object::parse(read_bytes(corpus_dir() / ck.object));
    VI_REQUIRE(co.has_value());
    auto k = ir::translate(*co, co->kernels[0]);
    VI_REQUIRE(k.has_value());
    auto in = interp::corpus_inputs(ck, ck.dispatch, 1);
    VI_REQUIRE(in.has_value());
    std::vector<std::vector<std::vector<uint8_t>>> results;
    for (vi::runtime::JobSystem* jobs : {static_cast<vi::runtime::JobSystem*>(nullptr), &one, &eight}) {
      auto args = *in;
      interp::Options opt;
      opt.jobs = jobs;
      auto r = interp::run_corpus(*k, ck, ck.dispatch, args, opt);
      if (!r) std::fprintf(stderr, "    %s: %s\n", ck.name.c_str(), r.error().message.c_str());
      VI_REQUIRE(r.has_value());
      results.push_back(std::move(args));
    }
    const bool same = results[0] == results[1] && results[0] == results[2];
    if (!same) std::fprintf(stderr, "    %s: outputs differ between worker counts\n", ck.name.c_str());
    VI_CHECK(same);
    VI_CHECK(results[0] != *in);  // the kernel did write something
  }
}
