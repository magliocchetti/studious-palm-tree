#include <immintrin.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <set>
#include <string>

#include "vi/core/log.h"
#include "vi/core/test.h"
#include "vi/runtime/cpuid.h"
#include "vi/runtime/topology.h"

using namespace vi::runtime;

namespace {
struct Raw {
  unsigned eax, ebx, ecx, edx;
};
Raw raw(unsigned leaf, unsigned sub = 0) {
  int r[4];
  __cpuidex(r, static_cast<int>(leaf), static_cast<int>(sub));
  return {static_cast<unsigned>(r[0]), static_cast<unsigned>(r[1]), static_cast<unsigned>(r[2]), static_cast<unsigned>(r[3])};
}
bool bit(unsigned v, int b) { return (v >> b) & 1u; }
}  // namespace

VI_TEST(cpuid_vendor_brand_signature) {
  const HostIsa isa = query_host_isa(false);
  VI_CHECK_EQ(isa.vendor.size(), size_t{12});
  VI_CHECK(isa.max_basic_leaf >= 1);
  VI_CHECK(!isa.brand.empty());
  // Display family/model recomputed independently from the raw signature (Intel SDM Vol. 2A, CPUID EAX=01H).
  const unsigned a = raw(1).eax;
  const unsigned fam = (a >> 8) & 0xF, model = (a >> 4) & 0xF, efam = (a >> 20) & 0xFF, emod = (a >> 16) & 0xF;
  VI_CHECK_EQ(isa.display_family, fam == 0xF ? fam + efam : fam);
  VI_CHECK_EQ(isa.display_model, (fam == 0x6 || fam == 0xF) ? (emod << 4) | model : model);
  VI_CHECK_EQ(isa.stepping, a & 0xFu);
  if (isa.brand.find("258V") != std::string::npos) {  // Lunar Lake: family 6, model 0xBD
    VI_CHECK_EQ(isa.display_family, 6u);
    VI_CHECK_EQ(isa.display_model, 0xBDu);
  }
  VI_INFO("cpuid: %s | %s | family %u model 0x%X stepping %u", isa.vendor.c_str(), isa.brand.c_str(), isa.display_family,
          isa.display_model, isa.stepping);
}

VI_TEST(cpuid_feature_table_well_formed) {
  const auto tab = feature_table();
  VI_CHECK_EQ(tab.size(), kFeatureCount);
  std::set<std::string> names;
  for (size_t i = 0; i < tab.size(); ++i) {
    VI_CHECK_EQ(static_cast<size_t>(tab[i].id), i);
    VI_CHECK(names.insert(tab[i].name).second);
    VI_CHECK(tab[i].bit < 32);
  }
}

// Independent cross-check of the bit table against raw CPUID (positions re-typed here from the SDM / AMD APM).
// Covers EVERY row of feature_table(): a row added to the table without an independent expectation here fails.
VI_TEST(cpuid_bits_match_raw_registers) {
  const HostIsa isa = query_host_isa(false);
  const unsigned maxbasic = raw(0).eax;
  const Raw l1 = raw(1), l7 = maxbasic >= 7 ? raw(7, 0) : Raw{0, 0, 0, 0};
  const Raw l71 = (maxbasic >= 7 && l7.eax >= 1) ? raw(7, 1) : Raw{0, 0, 0, 0};
  const Raw ld1 = maxbasic >= 0xD ? raw(0xD, 1) : Raw{0, 0, 0, 0};
  const unsigned maxext = raw(0x80000000u).eax;
  const Raw e1 = maxext >= 0x80000001u ? raw(0x80000001u) : Raw{0, 0, 0, 0};
  const Raw e7 = maxext >= 0x80000007u ? raw(0x80000007u) : Raw{0, 0, 0, 0};
  struct Expect {
    Feature f;
    bool v;
  };
  using F = Feature;
  const Expect ex[] = {
      // CPUID.01H:EDX / ECX
      {F::SSE, bit(l1.edx, 25)}, {F::SSE2, bit(l1.edx, 26)},
      {F::SSE3, bit(l1.ecx, 0)}, {F::PCLMULQDQ, bit(l1.ecx, 1)}, {F::SSSE3, bit(l1.ecx, 9)}, {F::FMA, bit(l1.ecx, 12)},
      {F::CX16, bit(l1.ecx, 13)}, {F::SSE4_1, bit(l1.ecx, 19)}, {F::SSE4_2, bit(l1.ecx, 20)}, {F::MOVBE, bit(l1.ecx, 22)},
      {F::POPCNT, bit(l1.ecx, 23)}, {F::AES, bit(l1.ecx, 25)}, {F::XSAVE, bit(l1.ecx, 26)}, {F::OSXSAVE, bit(l1.ecx, 27)},
      {F::AVX, bit(l1.ecx, 28)}, {F::F16C, bit(l1.ecx, 29)}, {F::RDRAND, bit(l1.ecx, 30)},
      // CPUID.(07H,0):EBX
      {F::FSGSBASE, bit(l7.ebx, 0)}, {F::BMI1, bit(l7.ebx, 3)}, {F::HLE, bit(l7.ebx, 4)}, {F::AVX2, bit(l7.ebx, 5)},
      {F::BMI2, bit(l7.ebx, 8)}, {F::ERMS, bit(l7.ebx, 9)}, {F::RTM, bit(l7.ebx, 11)}, {F::AVX512F, bit(l7.ebx, 16)},
      {F::AVX512DQ, bit(l7.ebx, 17)}, {F::RDSEED, bit(l7.ebx, 18)}, {F::ADX, bit(l7.ebx, 19)},
      {F::AVX512_IFMA, bit(l7.ebx, 21)}, {F::CLFLUSHOPT, bit(l7.ebx, 23)}, {F::CLWB, bit(l7.ebx, 24)},
      {F::AVX512PF, bit(l7.ebx, 26)}, {F::AVX512ER, bit(l7.ebx, 27)}, {F::AVX512CD, bit(l7.ebx, 28)},
      {F::SHA, bit(l7.ebx, 29)}, {F::AVX512BW, bit(l7.ebx, 30)}, {F::AVX512VL, bit(l7.ebx, 31)},
      // CPUID.(07H,0):ECX
      {F::PREFETCHWT1, bit(l7.ecx, 0)}, {F::AVX512_VBMI, bit(l7.ecx, 1)}, {F::WAITPKG, bit(l7.ecx, 5)},
      {F::AVX512_VBMI2, bit(l7.ecx, 6)}, {F::GFNI, bit(l7.ecx, 8)}, {F::VAES, bit(l7.ecx, 9)},
      {F::VPCLMULQDQ, bit(l7.ecx, 10)}, {F::AVX512_VNNI, bit(l7.ecx, 11)}, {F::AVX512_BITALG, bit(l7.ecx, 12)},
      {F::AVX512_VPOPCNTDQ, bit(l7.ecx, 14)}, {F::RDPID, bit(l7.ecx, 22)}, {F::CLDEMOTE, bit(l7.ecx, 25)},
      {F::MOVDIRI, bit(l7.ecx, 27)}, {F::MOVDIR64B, bit(l7.ecx, 28)},
      // CPUID.(07H,0):EDX
      {F::AVX512_4VNNIW, bit(l7.edx, 2)}, {F::AVX512_4FMAPS, bit(l7.edx, 3)}, {F::FSRM, bit(l7.edx, 4)},
      {F::AVX512_VP2INTERSECT, bit(l7.edx, 8)}, {F::SERIALIZE, bit(l7.edx, 14)}, {F::HYBRID, bit(l7.edx, 15)},
      {F::AMX_BF16, bit(l7.edx, 22)}, {F::AVX512_FP16, bit(l7.edx, 23)}, {F::AMX_TILE, bit(l7.edx, 24)},
      {F::AMX_INT8, bit(l7.edx, 25)},
      // CPUID.(07H,1):EAX
      {F::SHA512, bit(l71.eax, 0)}, {F::SM3, bit(l71.eax, 1)}, {F::SM4, bit(l71.eax, 2)}, {F::AVX_VNNI, bit(l71.eax, 4)},
      {F::AVX512_BF16, bit(l71.eax, 5)}, {F::CMPCCXADD, bit(l71.eax, 7)}, {F::FZLRM, bit(l71.eax, 10)},
      {F::FSRS, bit(l71.eax, 11)}, {F::FSRCS, bit(l71.eax, 12)}, {F::AMX_FP16, bit(l71.eax, 21)},
      {F::AVX_IFMA, bit(l71.eax, 23)},
      // CPUID.(07H,1):EDX
      {F::AVX_VNNI_INT8, bit(l71.edx, 4)}, {F::AVX_NE_CONVERT, bit(l71.edx, 5)}, {F::AMX_COMPLEX, bit(l71.edx, 8)},
      {F::AVX_VNNI_INT16, bit(l71.edx, 10)}, {F::PREFETCHI, bit(l71.edx, 14)}, {F::AVX10, bit(l71.edx, 19)},
      {F::APX_F, bit(l71.edx, 21)},
      // CPUID.(0DH,1):EAX
      {F::XSAVEOPT, bit(ld1.eax, 0)}, {F::XSAVEC, bit(ld1.eax, 1)}, {F::XSAVES, bit(ld1.eax, 3)},
      // CPUID.80000001H:ECX / EDX (AMD APM Fn8000_0001)
      {F::LAHF_SAHF, bit(e1.ecx, 0)}, {F::LZCNT, bit(e1.ecx, 5)}, {F::ABM, bit(e1.ecx, 5)}, {F::SSE4A, bit(e1.ecx, 6)},
      {F::PREFETCHW, bit(e1.ecx, 8)}, {F::XOP, bit(e1.ecx, 11)}, {F::FMA4, bit(e1.ecx, 16)}, {F::TBM, bit(e1.ecx, 21)},
      {F::NX, bit(e1.edx, 20)}, {F::PAGE1GB, bit(e1.edx, 26)}, {F::RDTSCP, bit(e1.edx, 27)}, {F::LM, bit(e1.edx, 29)},
      // CPUID.80000007H:EDX
      {F::INVARIANT_TSC, bit(e7.edx, 8)},
  };
  std::array<int, kFeatureCount> seen{};
  for (const auto& e : ex) {
    ++seen[static_cast<size_t>(e.f)];
    if (isa.cpuid_has(e.f) != e.v) {
      ::vi::test::report_failure(__FILE__, __LINE__, std::string("cpuid bit mismatch for ") + feature_name(e.f));
    }
  }
  for (size_t i = 0; i < kFeatureCount; ++i)
    if (seen[i] != 1)
      ::vi::test::report_failure(__FILE__, __LINE__,
                                 std::string("feature without exactly one independent expectation: ") +
                                     feature_name(static_cast<Feature>(i)));
}

VI_TEST(cpuid_os_state_consistency) {
  const HostIsa isa = query_host_isa(false);
  // OS-enabled AVX state from XGETBV(XCR0), recomputed here.
  const bool osxsave = bit(raw(1).ecx, 27);
  VI_CHECK_EQ(isa.osxsave, osxsave);
  const unsigned long long xcr0 = osxsave ? _xgetbv(0) : 0;
  VI_CHECK_EQ(isa.xcr0, static_cast<uint64_t>(xcr0));
  VI_CHECK_EQ(isa.os_avx, (xcr0 & 0x6) == 0x6);
  // AVX2 usable => OS AVX state enabled; and conversely the CPUID bit + OS state => usable.
  if (isa.has(Feature::AVX2)) VI_CHECK(isa.os_avx);
  if (isa.cpuid_has(Feature::AVX2) && isa.os_avx) VI_CHECK(isa.has(Feature::AVX2));
  if (!isa.os_avx512) VI_CHECK(!isa.has(Feature::AVX512F));
  // Usable is always a subset of what CPUID advertises.
  for (const auto& fi : feature_table())
    if (isa.has(fi.id)) VI_CHECK(isa.cpuid_has(fi.id));
  // x86-64 baseline.
  VI_CHECK(isa.has(Feature::SSE) && isa.has(Feature::SSE2) && isa.has(Feature::LM));
}

VI_TEST(cpuid_sse4a_equals_raw_bit) {
  const HostIsa isa = query_host_isa(false);
  const bool raw_sse4a = raw(0x80000000u).eax >= 0x80000001u && bit(raw(0x80000001u).ecx, 6);
  VI_CHECK_EQ(isa.has(Feature::SSE4A), raw_sse4a);
  if (isa.vendor == "GenuineIntel") VI_CHECK(!isa.has(Feature::SSE4A));  // AMD-only extension
}

VI_TEST(cpuid_hybrid_flag_consistent_with_topology) {
  const HostIsa isa = query_host_isa(false);
  VI_CHECK_EQ(isa.hybrid, bit(raw(7, 0).edx, 15));
  VI_CHECK_EQ(isa.hybrid, system_topology().classes.size() >= 2);
}

VI_TEST(cpuid_per_processor_core_types) {
  const HostIsa isa = query_host_isa(true);
  if (!isa.hybrid) VI_SKIP("not a hybrid CPU: leaf 1AH core types not enumerated");
  const Topology& t = system_topology();
  VI_REQUIRE(isa.core_types.size() == t.cpu_sets.size());
  for (const auto& c : isa.core_types) {
    VI_CHECK(c.measured);
    VI_CHECK(c.core_type == kCoreTypeAtom || c.core_type == kCoreTypeCore);
  }
  // Every Intel Core (P) processor must sit in a higher EfficiencyClass than every Intel Atom (E) processor.
  for (const auto& a : isa.core_types)
    for (const auto& b : isa.core_types)
      if (a.core_type == kCoreTypeCore && b.core_type == kCoreTypeAtom) VI_CHECK(a.efficiency_class > b.efficiency_class);
}

VI_TEST(cpuid_supported_names_and_json) {
  const HostIsa& isa = host_isa();
  const auto names = isa.supported_feature_names();
  VI_CHECK(std::find(names.begin(), names.end(), "SSE2") != names.end());
  if (isa.has(Feature::AVX2)) VI_CHECK(std::find(names.begin(), names.end(), "AVX2") != names.end());
  if (!isa.has(Feature::SSE4A)) VI_CHECK(std::find(names.begin(), names.end(), "SSE4A") == names.end());
  const auto j = to_json(isa);
  VI_REQUIRE(j.find("features") != nullptr);
  VI_CHECK(j.find("features")->is_array());
  std::string list;
  for (const auto& n : names) list += n + " ";
  VI_INFO("usable features (%zu): %s", names.size(), list.c_str());
}
