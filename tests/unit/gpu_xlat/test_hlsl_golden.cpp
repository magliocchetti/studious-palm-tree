// test_hlsl_golden: the HLSL emitted for three corpus kernels (float ALU with FMA, LDS + barrier loop, cross-lane
// permute) at their manifest work-group size equals tests/unit/gpu_xlat/golden/<kernel>.hlsl, and emitting again -
// from the same IR and from a fresh parse - gives the same bytes; a kernel name cannot inject HLSL. No DXC and no
// device: text only.
//
// Regenerating the golden files after an intended change (emitter or b2_ir): set VI_GPU_XLAT_UPDATE_GOLDEN=1, run this
// test once, then review the diff of tests/unit/gpu_xlat/golden/*.hlsl before committing it.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "gpu_xlat_test_util.h"
#include "vi/core/fs.h"
#include "vi/gpu_xlat/hlsl_emitter.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

bool update_golden() {
  const char* v = std::getenv("VI_GPU_XLAT_UPDATE_GOLDEN");
  return v != nullptr && std::string(v) == "1";
}

std::string without_cr(std::string s) {
  s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
  return s;
}

const interp::CorpusKernel& corpus_kernel(const std::vector<interp::CorpusKernel>& corpus, const std::string& name) {
  const auto it = std::find_if(corpus.begin(), corpus.end(), [&](const auto& c) { return c.name == name; });
  VI_REQUIRE(it != corpus.end());
  return *it;
}

void check_golden(const char* name) {
  require_tables();
  auto corpus = interp::load_corpus(corpus_manifest());
  VI_REQUIRE(corpus.has_value());
  const interp::CorpusKernel& ck = corpus_kernel(*corpus, name);
  const auto bytes = read_bytes(corpus_dir() / ck.object);
  auto co = code_object::parse(bytes);
  VI_REQUIRE(co.has_value() && co->kernels.size() == 1);
  hlsl::EmitOptions o;
  o.workgroup_size = ck.dispatch.workgroup_size;
  auto sh = hlsl::translate(*co, co->kernels[0], o);
  if (!sh) std::fprintf(stderr, "    %s: %s\n", name, sh.error().message.c_str());
  VI_REQUIRE(sh.has_value());

  // Deterministic: the same IR emits the same bytes, and so does a fresh parse + translation.
  auto k = ir::translate(*co, co->kernels[0]);
  VI_REQUIRE(k.has_value());
  auto again = hlsl::emit(*k, o);
  VI_REQUIRE(again.has_value());
  VI_CHECK(again->source == sh->source);
  auto co2 = code_object::parse(bytes);
  VI_REQUIRE(co2.has_value());
  auto fresh = hlsl::translate(*co2, co2->kernels[0], o);
  VI_REQUIRE(fresh.has_value());
  VI_CHECK(fresh->source == sh->source);

  // The shape the design requires.
  VI_CHECK(sh->source.find("[WaveSize(32)]") != std::string::npos);
  VI_CHECK(sh->source.find("switch (WaveReadLaneFirst(vi_block))") != std::string::npos);
  VI_CHECK_EQ(sh->profile, std::string("cs_6_6"));

  const std::string file = std::string(name) + ".hlsl";
  const std::filesystem::path golden = tests_dir() / "golden" / file;
  if (update_golden()) {
    std::error_code ec;
    std::filesystem::create_directories(golden.parent_path(), ec);
    VI_REQUIRE(vi::fs::atomic_write(golden, sh->source).has_value());
    std::fprintf(stderr, "    golden/%s rewritten (VI_GPU_XLAT_UPDATE_GOLDEN=1): review its diff\n", file.c_str());
  }
  auto want = vi::fs::read_file(golden);
  if (!want) std::fprintf(stderr, "    missing golden/%s (VI_GPU_XLAT_UPDATE_GOLDEN=1 creates it)\n", file.c_str());
  VI_REQUIRE(want.has_value());
  const bool equal = without_cr(*want) == sh->source;  // checkouts may convert line ends; the content must match
  if (!equal) {
    std::fprintf(stderr, "    golden/%s differs from the emitted HLSL (%zu vs %zu bytes)\n", file.c_str(),
                 without_cr(*want).size(), sh->source.size());
  }
  VI_CHECK(equal);
  std::printf("    %-16s %zu bytes of HLSL, %u threads, %u bytes groupshared\n", name, sh->source.size(), sh->threads,
              sh->groupshared_bytes);
}

}  // namespace

// A kernel name is ELF symbol bytes: a line break in it must not escape the header comment into the HLSL.
VI_TEST(hlsl_kernel_name_cannot_inject_hlsl) {
  require_tables();
  auto co = code_object::parse(read_bytes(corpus_dir() / "out" / "k00_fill_u32.o"));
  VI_REQUIRE(co.has_value() && co->kernels.size() == 1);
  auto k = ir::translate(*co, co->kernels[0]);
  VI_REQUIRE(k.has_value());
  k->info.name = "k00\r\n#error injected\n\x80";
  auto sh = hlsl::emit(*k);
  VI_REQUIRE(sh.has_value());
  VI_CHECK(sh->source.find("// k00??#error injected??: RDNA2") == 0);
  VI_CHECK(sh->source.find("\n#error") == std::string::npos);
}

VI_TEST(hlsl_golden_k04_f32_alu) { check_golden("k04_f32_alu"); }
VI_TEST(hlsl_golden_k08_lds_reduce) { check_golden("k08_lds_reduce"); }
VI_TEST(hlsl_golden_k11_bpermute) { check_golden("k11_bpermute"); }
