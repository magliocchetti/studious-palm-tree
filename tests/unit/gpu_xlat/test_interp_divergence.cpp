// test_interp_divergence: k06 (if / else-if / else) and k07 (nested loops with per-lane trip counts) match their C++
// references lane by lane, and the EXEC mask observed by the interpreter behaves like the hardware's: the arms of
// the divergent if partition the active lanes, loop bodies only ever run a subset of them, and EXEC is restored to
// the pre-branch mask at the reconvergence point. The trace comes from the unoptimised IR, where every VALU write is
// a Predicate on EXEC.
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "../../gpu_corpus/ref/k06_divergent_if.h"
#include "../../gpu_corpus/ref/k07_nested_loop_divergent.h"
#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;
namespace gc = vi::gpu_corpus;

namespace {

struct Case {
  interp::CorpusKernel ck;
  code_object::CodeObject co;
};

Case load(const std::string& name) {
  auto corpus = interp::load_corpus(corpus_manifest());
  VI_REQUIRE(corpus.has_value());
  for (auto& ck : *corpus) {
    if (ck.name != name) continue;
    auto co = code_object::parse(read_bytes(corpus_dir() / ck.object));
    VI_REQUIRE(co.has_value());
    return {std::move(ck), std::move(*co)};
  }
  VI_REQUIRE(false);
  return {};
}

// The program points the checks rely on, asserted against the committed object so a rebuilt corpus fails loudly.
void expect_at(const Case& c, uint64_t pc, const char* name) {
  const auto& code = c.co.kernels[0].code;
  VI_REQUIRE(pc + 4 <= code.size());
  auto d = decode_one(std::span<const uint8_t>(code).subspan(pc), pc);
  VI_REQUIRE(d.has_value());
  if (std::string(d->name) != name) {
    std::fprintf(stderr, "    pc 0x%llx is %s, expected %s\n", static_cast<unsigned long long>(pc), d->name, name);
  }
  VI_REQUIRE(std::string(d->name) == name);
}

using WaveKey = std::pair<uint32_t, uint32_t>;  // work-group, wave
struct Trace {
  std::map<std::tuple<uint32_t, uint32_t, uint64_t>, uint32_t> first;  // first EXEC seen per (group, wave, pc)
  std::map<std::tuple<uint32_t, uint32_t, uint64_t>, std::vector<uint32_t>> all;
  std::set<WaveKey> waves;
  uint32_t at(WaveKey w, uint64_t pc) const {
    const auto it = first.find({w.first, w.second, pc});
    return it == first.end() ? 0u : it->second;  // never reached: the branch skipped it because EXEC was zero
  }
};

// Runs seed `seed`, checks the output against `ref` element by element and returns the EXEC trace.
template <class RefFn>
Trace run_traced(const Case& c, uint32_t seed, const char* out_name, RefFn&& ref) {
  auto k = ir::translate(c.co, c.co.kernels[0], {.optimize = false});
  VI_REQUIRE(k.has_value());
  auto in = interp::corpus_inputs(c.ck, c.ck.dispatch, seed);
  VI_REQUIRE(in.has_value());
  std::vector<std::vector<uint8_t>> got = *in;
  Trace t;
  interp::Options opt;
  opt.exec_trace = [&](const interp::ExecEvent& e) {
    t.first.try_emplace({e.workgroup, e.wave, e.pc}, e.exec);
    t.all[{e.workgroup, e.wave, e.pc}].push_back(e.exec);
    t.waves.insert({e.workgroup, e.wave});
  };
  auto r = interp::run_corpus(*k, c.ck, c.ck.dispatch, got, opt);
  VI_REQUIRE(r.has_value());

  const auto& margs = *c.ck.args.as_array();
  size_t out_index = margs.size();
  for (size_t i = 0; i < margs.size(); ++i) {
    if (*margs[i].find("name")->as_string() == out_name) out_index = i;
  }
  VI_REQUIRE(out_index < margs.size());
  std::vector<uint32_t> want = ref(*in);
  std::vector<uint32_t> have(want.size());
  VI_REQUIRE(got[out_index].size() == want.size() * 4);
  std::memcpy(have.data(), got[out_index].data(), got[out_index].size());
  size_t bad = 0;
  for (size_t i = 0; i < want.size(); ++i) {
    if (want[i] != have[i] && bad++ < 5) {
      std::fprintf(stderr, "    %s seed %u: element %zu (lane %zu) want 0x%08x got 0x%08x\n", c.ck.name.c_str(), seed, i,
                   i % 32, want[i], have[i]);
    }
  }
  VI_CHECK_EQ(bad, size_t{0});
  return t;
}

uint32_t u32_arg(const Case& c, const std::vector<std::vector<uint8_t>>& in, const char* name) {
  const auto& margs = *c.ck.args.as_array();
  for (size_t i = 0; i < margs.size(); ++i) {
    if (*margs[i].find("name")->as_string() == name) {
      uint32_t v;
      std::memcpy(&v, in[i].data(), 4);
      return v;
    }
  }
  VI_REQUIRE(false);
  return 0;
}

template <class T>
std::vector<T> typed(const std::vector<uint8_t>& b) {
  std::vector<T> v(b.size() / sizeof(T));
  std::memcpy(v.data(), b.data(), b.size());
  return v;
}

// Lanes of `wave` in work-group `group` whose global id is below n (the kernels' bounds check).
uint32_t in_range(const Case& c, WaveKey w, uint32_t n) {
  const uint32_t lsx = c.ck.dispatch.workgroup_size[0];
  uint32_t m = 0;
  for (uint32_t l = 0; l < 32; ++l) {
    const uint32_t local = w.second * 32 + l;
    if (local < lsx && w.first * lsx + local < n) m |= 1u << l;
  }
  return m;
}

}  // namespace

VI_TEST(interp_divergence_k06_if_else_partition_and_reconvergence) {
  require_tables();
  const Case c = load("k06_divergent_if");
  // Outer bounds check -> load (0x50); inner arms: v & 3 in {2,3} (load at 0x88), == 1 (v_xor at 0xac), == 0 (v_and
  // at 0xc8); all lanes reconverge before the store at 0xec (out/k06_divergent_if.s).
  expect_at(c, 0x50, "GLOBAL_LOAD_DWORD");
  expect_at(c, 0x88, "GLOBAL_LOAD_DWORD");
  expect_at(c, 0xAC, "V_XOR_B32");
  expect_at(c, 0xC8, "V_AND_B32");
  expect_at(c, 0xEC, "GLOBAL_STORE_DWORD");
  for (uint32_t seed : c.ck.seeds) {
    auto in = interp::corpus_inputs(c.ck, c.ck.dispatch, seed);
    VI_REQUIRE(in.has_value());
    const uint32_t n = u32_arg(c, *in, "n");
    const Trace t = run_traced(c, seed, "out", [&](const std::vector<std::vector<uint8_t>>& args) {
      auto out = typed<uint32_t>(args[2]);
      gc::ref_k06_divergent_if({n, u32_arg(c, args, "lsx")}, typed<uint32_t>(args[0]), typed<uint32_t>(args[1]), out,
                               {c.ck.dispatch.grid, c.ck.dispatch.workgroup_size});
      return out;
    });
    VI_CHECK(!t.waves.empty());
    for (const WaveKey& w : t.waves) {
      const uint32_t outer = t.at(w, 0x50);
      const uint32_t a1 = t.at(w, 0x88), a2 = t.at(w, 0xAC), a3 = t.at(w, 0xC8);
      VI_CHECK_EQ(outer, in_range(c, w, n));
      VI_CHECK_EQ(a1 | a2 | a3, outer);                          // every active lane takes an arm ...
      VI_CHECK((a1 & a2) == 0 && (a1 & a3) == 0 && (a2 & a3) == 0);  // ... and only one
      VI_CHECK_EQ(t.at(w, 0xEC), outer);                         // EXEC restored at reconvergence
    }
  }
}

VI_TEST(interp_divergence_k07_nested_loops_restore_exec) {
  require_tables();
  const Case c = load("k07_nested_loop_divergent");
  // Load before the loops (0x4c), inner-loop body (v_mul_lo_u32 at 0x9c), store after both loops (0x100).
  expect_at(c, 0x4C, "GLOBAL_LOAD_DWORD");
  expect_at(c, 0x9C, "V_MUL_LO_U32");
  expect_at(c, 0x100, "GLOBAL_STORE_DWORD");
  size_t iterations = 0;
  for (uint32_t seed : c.ck.seeds) {
    auto in = interp::corpus_inputs(c.ck, c.ck.dispatch, seed);
    VI_REQUIRE(in.has_value());
    const uint32_t n = u32_arg(c, *in, "n");
    const Trace t = run_traced(c, seed, "out", [&](const std::vector<std::vector<uint8_t>>& args) {
      auto out = typed<uint32_t>(args[1]);
      gc::ref_k07_nested_loop_divergent({n, u32_arg(c, args, "lsx")}, typed<uint32_t>(args[0]), out,
                                        {c.ck.dispatch.grid, c.ck.dispatch.workgroup_size});
      return out;
    });
    for (const WaveKey& w : t.waves) {
      const uint32_t outer = t.at(w, 0x4C);
      VI_CHECK_EQ(outer, in_range(c, w, n));
      uint32_t ran = 0;
      const auto it = t.all.find({w.first, w.second, 0x9C});
      if (it != t.all.end()) {
        for (uint32_t e : it->second) {
          VI_CHECK((e & ~outer) == 0);  // loop iterations never revive inactive lanes
          ran |= e;
        }
        iterations += it->second.size();
      }
      VI_CHECK_EQ(ran, outer);          // every active lane runs the inner body at least once
      VI_CHECK_EQ(t.at(w, 0x100), outer);  // EXEC restored after both loops
    }
  }
  std::printf("    %zu traced inner-loop iterations\n", iterations);
}
