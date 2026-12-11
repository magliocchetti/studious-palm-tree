// test_interp_corpus: every gfx1030 corpus kernel, every manifest seed and launch, interpreted from its IR, matches
// the C++ reference (tests/gpu_corpus/ref): integer buffers bit-exact, float buffers within the manifest's
// ulp_budget. The unoptimised IR is run too (seed 1), so the passes are checked against the same oracle. The
// interpreter's input generators are cross-checked against the reference header's.
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../../gpu_corpus/ref/k00_fill_u32.h"
#include "../../gpu_corpus/ref/k01_vec_add_i32.h"
#include "../../gpu_corpus/ref/k02_saxpy_f32.h"
#include "../../gpu_corpus/ref/k03_int_alu.h"
#include "../../gpu_corpus/ref/k04_f32_alu.h"
#include "../../gpu_corpus/ref/k05_i64_alu.h"
#include "../../gpu_corpus/ref/k06_divergent_if.h"
#include "../../gpu_corpus/ref/k07_nested_loop_divergent.h"
#include "../../gpu_corpus/ref/k08_lds_reduce.h"
#include "../../gpu_corpus/ref/k09_atomic_add_global.h"
#include "../../gpu_corpus/ref/k10_wave_builtins.h"
#include "../../gpu_corpus/ref/k11_bpermute.h"
#include "../../gpu_corpus/ref/k12_struct_kernarg.h"
#include "../../gpu_corpus/ref/k13_multi_dim.h"
#include "../../gpu_corpus/ref/k14_f16_convert.h"
#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;
namespace gc = vi::gpu_corpus;

namespace {

using Args = std::vector<std::vector<uint8_t>>;

// Typed access to the argument bytes of one launch, by manifest argument name.
class Ref {
 public:
  Ref(const interp::CorpusKernel& ck, const interp::Dispatch& d, Args& args) : ck_(ck), args_(args) {
    grid.groups = d.grid;
    grid.local = d.workgroup_size;
  }
  template <class T>
  std::vector<T> buf(const char* name) const {
    const auto& b = args_[index(name)];
    std::vector<T> v(b.size() / sizeof(T));
    std::memcpy(v.data(), b.data(), v.size() * sizeof(T));
    return v;
  }
  template <class T>
  void put(const char* name, const std::vector<T>& v) {
    std::memcpy(args_[index(name)].data(), v.data(), v.size() * sizeof(T));
  }
  uint32_t u32(const char* name, size_t offset = 0) const {
    uint32_t v;
    std::memcpy(&v, args_[index(name)].data() + offset, 4);
    return v;
  }
  float f32(const char* name, size_t offset = 0) const { return std::bit_cast<float>(u32(name, offset)); }

  gc::Grid grid;

 private:
  size_t index(const char* name) const {
    const auto& a = *ck_.args.as_array();
    for (size_t i = 0; i < a.size(); ++i) {
      if (*a[i].find("name")->as_string() == name) return i;
    }
    std::fprintf(stderr, "    no argument '%s'\n", name);
    VI_REQUIRE(false);
    return 0;
  }
  const interp::CorpusKernel& ck_;
  Args& args_;
};

const std::map<std::string, std::function<void(Ref&)>>& references() {
  static const std::map<std::string, std::function<void(Ref&)>> m = {
      {"k00_fill_u32",
       [](Ref& r) {
         auto out = r.buf<uint32_t>("out");
         gc::ref_k00_fill_u32({r.u32("value"), r.u32("n"), r.u32("lsx")}, out, r.grid);
         r.put("out", out);
       }},
      {"k01_vec_add_i32",
       [](Ref& r) {
         auto c = r.buf<int32_t>("c");
         gc::ref_k01_vec_add_i32({r.u32("n"), r.u32("lsx")}, r.buf<int32_t>("a"), r.buf<int32_t>("b"), c, r.grid);
         r.put("c", c);
       }},
      {"k02_saxpy_f32",
       [](Ref& r) {
         auto y = r.buf<float>("y");
         gc::ref_k02_saxpy_f32({r.f32("a"), r.u32("n"), r.u32("lsx")}, r.buf<float>("x"), y, r.grid);
         r.put("y", y);
       }},
      {"k03_int_alu",
       [](Ref& r) {
         auto out = r.buf<uint32_t>("out");
         gc::ref_k03_int_alu({r.u32("n"), r.u32("lsx")}, r.buf<uint32_t>("a"), r.buf<uint32_t>("b"), out, r.grid);
         r.put("out", out);
       }},
      {"k04_f32_alu",
       [](Ref& r) {
         auto out = r.buf<float>("out");
         gc::ref_k04_f32_alu({r.u32("n"), r.u32("lsx")}, r.buf<float>("a"), r.buf<float>("b"), r.buf<float>("c"), out,
                             r.grid);
         r.put("out", out);
       }},
      {"k05_i64_alu",
       [](Ref& r) {
         auto out = r.buf<uint64_t>("out");
         gc::ref_k05_i64_alu({r.u32("n"), r.u32("lsx")}, r.buf<uint64_t>("a"), r.buf<uint64_t>("b"), out, r.grid);
         r.put("out", out);
       }},
      {"k06_divergent_if",
       [](Ref& r) {
         auto out = r.buf<uint32_t>("out");
         gc::ref_k06_divergent_if({r.u32("n"), r.u32("lsx")}, r.buf<uint32_t>("in"), r.buf<uint32_t>("tbl"), out,
                                  r.grid);
         r.put("out", out);
       }},
      {"k07_nested_loop_divergent",
       [](Ref& r) {
         auto out = r.buf<uint32_t>("out");
         gc::ref_k07_nested_loop_divergent({r.u32("n"), r.u32("lsx")}, r.buf<uint32_t>("in"), out, r.grid);
         r.put("out", out);
       }},
      {"k08_lds_reduce",
       [](Ref& r) {
         auto out = r.buf<uint32_t>("out");
         gc::ref_k08_lds_reduce({r.u32("n"), r.u32("lsx")}, r.buf<uint32_t>("in"), out, r.grid);
         r.put("out", out);
       }},
      {"k09_atomic_add_global",
       [](Ref& r) {
         auto bins = r.buf<uint32_t>("bins");
         gc::ref_k09_atomic_add_global({r.u32("n"), r.u32("lsx")}, r.buf<uint32_t>("in"), bins, r.grid);
         r.put("bins", bins);
       }},
      {"k10_wave_builtins",
       [](Ref& r) {
         auto out = r.buf<uint32_t>("out");
         gc::ref_k10_wave_builtins({r.u32("lsx")}, r.buf<uint32_t>("in"), out, r.grid);
         r.put("out", out);
       }},
      {"k11_bpermute",
       [](Ref& r) {
         auto out = r.buf<uint32_t>("out");
         gc::ref_k11_bpermute({r.u32("lsx")}, r.buf<uint32_t>("in"), out, r.grid);
         r.put("out", out);
       }},
      {"k12_struct_kernarg",
       [](Ref& r) {
         auto out = r.buf<uint32_t>("out");
         auto outf = r.buf<float>("outf");
         const gc::K12Params p{r.u32("p", 0), r.u32("p", 4), static_cast<int32_t>(r.u32("p", 8)), r.f32("p", 12)};
         gc::ref_k12_struct_kernarg({p, r.u32("n"), r.u32("lsx")}, r.buf<uint32_t>("in"), out, outf, r.grid);
         r.put("out", out);
         r.put("outf", outf);
       }},
      {"k13_multi_dim",
       [](Ref& r) {
         auto out = r.buf<uint32_t>("out");
         gc::ref_k13_multi_dim({r.u32("width"), r.u32("height"), r.u32("lsx"), r.u32("lsy")}, r.buf<uint32_t>("in"),
                               out, r.grid);
         r.put("out", out);
       }},
      {"k14_f16_convert",
       [](Ref& r) {
         auto out16 = r.buf<uint16_t>("out16");
         auto back = r.buf<float>("back");
         auto sq16 = r.buf<uint16_t>("sq16");
         gc::ref_k14_f16_convert({r.u32("n"), r.u32("lsx")}, r.buf<float>("in"), out16, back, sq16, r.grid);
         r.put("out16", out16);
         r.put("back", back);
         r.put("sq16", sq16);
       }},
  };
  return m;
}

// Compares every buffer argument; returns the largest ulp distance seen in float buffers.
uint64_t compare(const interp::CorpusKernel& ck, const Args& want, const Args& got, const char* what) {
  const auto& margs = *ck.args.as_array();
  uint64_t max_ulp = 0;
  size_t reported = 0;
  for (size_t i = 0; i < margs.size(); ++i) {
    if (*margs[i].find("kind")->as_string() != "buffer") continue;
    const std::string elem = *margs[i].find("elem")->as_string();
    const std::string name = *margs[i].find("name")->as_string();
    VI_REQUIRE(want[i].size() == got[i].size());
    const size_t es = elem == "u64" ? 8 : elem == "f16" ? 2 : 4;
    for (size_t e = 0; e * es < want[i].size(); ++e) {
      uint64_t w = 0, g = 0;
      std::memcpy(&w, want[i].data() + e * es, es);
      std::memcpy(&g, got[i].data() + e * es, es);
      uint64_t ulp = w == g ? 0 : ~uint64_t{0};
      if (elem == "f32") ulp = gc::ulp_distance(std::bit_cast<float>(uint32_t(w)), std::bit_cast<float>(uint32_t(g)));
      if (elem == "f16") ulp = gc::ulp_distance_f16(uint16_t(w), uint16_t(g));
      const bool is_float = elem == "f32" || elem == "f16";
      if (is_float && ulp != ~uint64_t{0}) max_ulp = std::max(max_ulp, ulp);
      const bool ok = is_float ? ulp <= ck.ulp_budget : w == g;
      if (!ok && reported++ < 5) {
        std::fprintf(stderr, "    %s %s: %s[%zu] want 0x%llx got 0x%llx\n", ck.name.c_str(), what, name.c_str(), e,
                     static_cast<unsigned long long>(w), static_cast<unsigned long long>(g));
      }
      VI_CHECK(ok);
    }
  }
  return max_ulp;
}

void check_generators(const interp::CorpusKernel& ck, const Args& in, uint32_t seed) {
  const auto& margs = *ck.args.as_array();
  for (size_t i = 0; i < margs.size(); ++i) {
    const auto& a = margs[i];
    if (*a.find("kind")->as_string() != "buffer") continue;
    const std::string gen = *a.find("init")->find("gen")->as_string();
    const auto index = static_cast<uint32_t>(*a.find("index")->as_uint64());
    std::vector<uint8_t> want(in[i].size(), 0);
    if (gen == "u32") {
      std::vector<uint32_t> v(want.size() / 4);
      gc::gen_u32(std::span<uint32_t>(v), seed, index);
      std::memcpy(want.data(), v.data(), want.size());
    } else if (gen == "u64") {
      std::vector<uint64_t> v(want.size() / 8);
      gc::gen_u64(v, seed, index);
      std::memcpy(want.data(), v.data(), want.size());
    } else if (gen == "f32") {
      std::vector<float> v(want.size() / 4);
      const auto* init = a.find("init");
      gc::gen_f32(v, seed, index, static_cast<int>(*init->find("emin")->as_int64()),
                  static_cast<int>(*init->find("emax")->as_int64()), *init->find("signed")->as_bool());
      std::memcpy(want.data(), v.data(), want.size());
    } else {
      VI_CHECK_EQ(gen, std::string("zero"));
    }
    VI_CHECK(want == in[i]);
  }
}

}  // namespace

VI_TEST(interp_corpus_matches_references) {
  require_tables();
  auto corpus = interp::load_corpus(corpus_manifest());
  VI_REQUIRE(corpus.has_value() && corpus->size() >= 12);
  size_t runs = 0;
  for (const interp::CorpusKernel& ck : *corpus) {
    const auto ref = references().find(ck.name);
    if (ref == references().end()) std::fprintf(stderr, "    no reference adapter for %s\n", ck.name.c_str());
    VI_REQUIRE(ref != references().end());
    auto co = code_object::parse(read_bytes(corpus_dir() / ck.object));
    VI_REQUIRE(co.has_value() && co->kernels.size() == 1);
    auto optimized = ir::translate(*co, co->kernels[0]);
    auto plain = ir::translate(*co, co->kernels[0], {.optimize = false});
    VI_REQUIRE(optimized.has_value() && plain.has_value());

    std::vector<interp::Dispatch> launches{ck.dispatch};
    launches.insert(launches.end(), ck.alt_dispatches.begin(), ck.alt_dispatches.end());
    VI_REQUIRE(!ck.seeds.empty());
    uint64_t max_ulp = 0;
    for (const interp::Dispatch& d : launches) {
      for (uint32_t seed : ck.seeds) {
        auto in = interp::corpus_inputs(ck, d, seed);
        if (!in) std::fprintf(stderr, "    %s: %s\n", ck.name.c_str(), in.error().c_str());
        VI_REQUIRE(in.has_value());
        check_generators(ck, *in, seed);
        Args want = *in;
        Ref r(ck, d, want);
        ref->second(r);
        for (const ir::Kernel* k : {&*optimized, &*plain}) {
          if (k == &*plain && seed != ck.seeds.front()) continue;
          Args got = *in;
          auto run = interp::run_corpus(*k, ck, d, got);
          if (!run) {
            std::fprintf(stderr, "    %s seed %u: %s at pc 0x%llx\n", ck.name.c_str(), seed, run.error().message.c_str(),
                         static_cast<unsigned long long>(run.error().pc));
          }
          VI_REQUIRE(run.has_value());
          max_ulp = std::max(max_ulp, compare(ck, want, got, k == &*plain ? "(unoptimised)" : "(optimised)"));
          ++runs;
        }
      }
    }
    std::printf("    %-26s %zu launch(es) x %zu seed(s) match, max ulp %llu (budget %u)\n", ck.name.c_str(),
                launches.size(), ck.seeds.size(), static_cast<unsigned long long>(max_ulp), ck.ulp_budget);
  }
  std::printf("    %zu interpreter runs\n", runs);
}
