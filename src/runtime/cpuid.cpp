#include "vi/runtime/cpuid.h"

#include <windows.h>
#include <immintrin.h>
#include <intrin.h>

#include <cstdio>
#include <cstring>
#include <thread>

#include "vi/core/log.h"
#include "vi/runtime/thread_policy.h"
#include "vi/runtime/topology.h"

namespace vi::runtime {
namespace {

using enum Feature;
using R = CpuReg;
using X = XState;

constexpr uint32_t kExt1 = 0x80000001u;
constexpr uint32_t kExt7 = 0x80000007u;

// Bit positions. Intel SDM Vol. 2A, CPUID instruction reference:
//   Table 3-10 "Feature Information Returned in the ECX Register" (leaf 01H ECX),
//   Table 3-11 "More on Feature Information Returned in the EDX Register" (leaf 01H EDX),
//   Table 3-8  "Information Returned by CPUID Instruction" for leaf 07H sub-leaf 0 (EBX/ECX/EDX), sub-leaf 1
//              (EAX/EDX), leaf 0DH sub-leaf 1 (EAX), leaf 80000001H, leaf 80000007H; leaf 24H per the Intel AVX10
//              architecture specification.
// AMD-only bits: AMD64 APM Vol. 3, Appendix E.4.2 "Function 8000_0001h" (CPUID Fn8000_0001_ECX).
constexpr FeatureInfo kTable[] = {
    // ---- CPUID.01H:EDX
    {SSE, "SSE", 1, 0, R::Edx, 25, X::None},
    {SSE2, "SSE2", 1, 0, R::Edx, 26, X::None},
    // ---- CPUID.01H:ECX
    {SSE3, "SSE3", 1, 0, R::Ecx, 0, X::None},
    {PCLMULQDQ, "PCLMULQDQ", 1, 0, R::Ecx, 1, X::None},
    {SSSE3, "SSSE3", 1, 0, R::Ecx, 9, X::None},
    {FMA, "FMA", 1, 0, R::Ecx, 12, X::Avx},
    {CX16, "CMPXCHG16B", 1, 0, R::Ecx, 13, X::None},
    {SSE4_1, "SSE4.1", 1, 0, R::Ecx, 19, X::None},
    {SSE4_2, "SSE4.2", 1, 0, R::Ecx, 20, X::None},
    {MOVBE, "MOVBE", 1, 0, R::Ecx, 22, X::None},
    {POPCNT, "POPCNT", 1, 0, R::Ecx, 23, X::None},
    {AES, "AES", 1, 0, R::Ecx, 25, X::None},
    {XSAVE, "XSAVE", 1, 0, R::Ecx, 26, X::None},
    {OSXSAVE, "OSXSAVE", 1, 0, R::Ecx, 27, X::None},
    {AVX, "AVX", 1, 0, R::Ecx, 28, X::Avx},
    {F16C, "F16C", 1, 0, R::Ecx, 29, X::Avx},
    {RDRAND, "RDRAND", 1, 0, R::Ecx, 30, X::None},
    // ---- CPUID.(EAX=07H,ECX=0):EBX
    {FSGSBASE, "FSGSBASE", 7, 0, R::Ebx, 0, X::None},
    {BMI1, "BMI1", 7, 0, R::Ebx, 3, X::None},
    {HLE, "HLE", 7, 0, R::Ebx, 4, X::None},
    {AVX2, "AVX2", 7, 0, R::Ebx, 5, X::Avx},
    {BMI2, "BMI2", 7, 0, R::Ebx, 8, X::None},
    {ERMS, "ERMS", 7, 0, R::Ebx, 9, X::None},  // Enhanced REP MOVSB/STOSB
    {RTM, "RTM", 7, 0, R::Ebx, 11, X::None},
    {AVX512F, "AVX512F", 7, 0, R::Ebx, 16, X::Avx512},
    {AVX512DQ, "AVX512DQ", 7, 0, R::Ebx, 17, X::Avx512},
    {RDSEED, "RDSEED", 7, 0, R::Ebx, 18, X::None},
    {ADX, "ADX", 7, 0, R::Ebx, 19, X::None},
    {AVX512_IFMA, "AVX512_IFMA", 7, 0, R::Ebx, 21, X::Avx512},
    {CLFLUSHOPT, "CLFLUSHOPT", 7, 0, R::Ebx, 23, X::None},
    {CLWB, "CLWB", 7, 0, R::Ebx, 24, X::None},
    {AVX512PF, "AVX512PF", 7, 0, R::Ebx, 26, X::Avx512},
    {AVX512ER, "AVX512ER", 7, 0, R::Ebx, 27, X::Avx512},
    {AVX512CD, "AVX512CD", 7, 0, R::Ebx, 28, X::Avx512},
    {SHA, "SHA", 7, 0, R::Ebx, 29, X::None},
    {AVX512BW, "AVX512BW", 7, 0, R::Ebx, 30, X::Avx512},
    {AVX512VL, "AVX512VL", 7, 0, R::Ebx, 31, X::Avx512},
    // ---- CPUID.(EAX=07H,ECX=0):ECX
    {PREFETCHWT1, "PREFETCHWT1", 7, 0, R::Ecx, 0, X::None},
    {AVX512_VBMI, "AVX512_VBMI", 7, 0, R::Ecx, 1, X::Avx512},
    {WAITPKG, "WAITPKG", 7, 0, R::Ecx, 5, X::None},
    {AVX512_VBMI2, "AVX512_VBMI2", 7, 0, R::Ecx, 6, X::Avx512},
    {GFNI, "GFNI", 7, 0, R::Ecx, 8, X::None},  // has a legacy-SSE encoding; VEX/EVEX forms additionally need AVX
    {VAES, "VAES", 7, 0, R::Ecx, 9, X::Avx},
    {VPCLMULQDQ, "VPCLMULQDQ", 7, 0, R::Ecx, 10, X::Avx},
    {AVX512_VNNI, "AVX512_VNNI", 7, 0, R::Ecx, 11, X::Avx512},
    {AVX512_BITALG, "AVX512_BITALG", 7, 0, R::Ecx, 12, X::Avx512},
    {AVX512_VPOPCNTDQ, "AVX512_VPOPCNTDQ", 7, 0, R::Ecx, 14, X::Avx512},
    {RDPID, "RDPID", 7, 0, R::Ecx, 22, X::None},
    {CLDEMOTE, "CLDEMOTE", 7, 0, R::Ecx, 25, X::None},
    {MOVDIRI, "MOVDIRI", 7, 0, R::Ecx, 27, X::None},
    {MOVDIR64B, "MOVDIR64B", 7, 0, R::Ecx, 28, X::None},
    // ---- CPUID.(EAX=07H,ECX=0):EDX
    {AVX512_4VNNIW, "AVX512_4VNNIW", 7, 0, R::Edx, 2, X::Avx512},
    {AVX512_4FMAPS, "AVX512_4FMAPS", 7, 0, R::Edx, 3, X::Avx512},
    {FSRM, "FSRM", 7, 0, R::Edx, 4, X::None},  // Fast Short REP MOV
    {AVX512_VP2INTERSECT, "AVX512_VP2INTERSECT", 7, 0, R::Edx, 8, X::Avx512},
    {SERIALIZE, "SERIALIZE", 7, 0, R::Edx, 14, X::None},
    {HYBRID, "HYBRID", 7, 0, R::Edx, 15, X::None},
    {AMX_BF16, "AMX_BF16", 7, 0, R::Edx, 22, X::Amx},
    {AVX512_FP16, "AVX512_FP16", 7, 0, R::Edx, 23, X::Avx512},
    {AMX_TILE, "AMX_TILE", 7, 0, R::Edx, 24, X::Amx},
    {AMX_INT8, "AMX_INT8", 7, 0, R::Edx, 25, X::Amx},
    // ---- CPUID.(EAX=07H,ECX=1):EAX
    {SHA512, "SHA512", 7, 1, R::Eax, 0, X::Avx},  // VEX-encoded (VSHA512*)
    {SM3, "SM3", 7, 1, R::Eax, 1, X::Avx},        // VEX-encoded (VSM3*)
    {SM4, "SM4", 7, 1, R::Eax, 2, X::Avx},        // VEX-encoded (VSM4*)
    {AVX_VNNI, "AVX_VNNI", 7, 1, R::Eax, 4, X::Avx},
    {AVX512_BF16, "AVX512_BF16", 7, 1, R::Eax, 5, X::Avx512},
    {CMPCCXADD, "CMPCCXADD", 7, 1, R::Eax, 7, X::None},
    {FZLRM, "FZLRM", 7, 1, R::Eax, 10, X::None},  // fast zero-length REP MOVSB
    {FSRS, "FSRS", 7, 1, R::Eax, 11, X::None},    // fast short REP STOSB
    {FSRCS, "FSRCS", 7, 1, R::Eax, 12, X::None},  // fast short REP CMPSB / REP SCASB
    {AMX_FP16, "AMX_FP16", 7, 1, R::Eax, 21, X::Amx},
    {AVX_IFMA, "AVX_IFMA", 7, 1, R::Eax, 23, X::Avx},
    // ---- CPUID.(EAX=07H,ECX=1):EDX
    {AVX_VNNI_INT8, "AVX_VNNI_INT8", 7, 1, R::Edx, 4, X::Avx},
    {AVX_NE_CONVERT, "AVX_NE_CONVERT", 7, 1, R::Edx, 5, X::Avx},
    {AMX_COMPLEX, "AMX_COMPLEX", 7, 1, R::Edx, 8, X::Amx},
    {AVX_VNNI_INT16, "AVX_VNNI_INT16", 7, 1, R::Edx, 10, X::Avx},
    {PREFETCHI, "PREFETCHI", 7, 1, R::Edx, 14, X::None},
    {AVX10, "AVX10", 7, 1, R::Edx, 19, X::Avx512},  // AVX10 uses opmask/EVEX state (version in leaf 24H)
    {APX_F, "APX_F", 7, 1, R::Edx, 21, X::None},    // usable only with XCR0[19]; checked separately below
    // ---- CPUID.(EAX=0DH,ECX=1):EAX
    {XSAVEOPT, "XSAVEOPT", 0xD, 1, R::Eax, 0, X::None},
    {XSAVEC, "XSAVEC", 0xD, 1, R::Eax, 1, X::None},
    {XSAVES, "XSAVES", 0xD, 1, R::Eax, 3, X::None},
    // ---- CPUID.80000001H:ECX (Intel names; AMD APM names in comments)
    {LAHF_SAHF, "LAHF_SAHF", kExt1, 0, R::Ecx, 0, X::None},  // LAHF/SAHF in 64-bit mode (AMD: LahfSahf)
    {LZCNT, "LZCNT", kExt1, 0, R::Ecx, 5, X::None},          // Intel: LZCNT
    {ABM, "ABM", kExt1, 0, R::Ecx, 5, X::None},              // AMD: ABM (LZCNT) -- same bit as LZCNT
    {SSE4A, "SSE4A", kExt1, 0, R::Ecx, 6, X::None},          // AMD only
    {PREFETCHW, "PREFETCHW", kExt1, 0, R::Ecx, 8, X::None},  // Intel: PREFETCHW, AMD: 3DNowPrefetch
    {XOP, "XOP", kExt1, 0, R::Ecx, 11, X::Avx},              // AMD only (VEX-like, uses YMM state)
    {FMA4, "FMA4", kExt1, 0, R::Ecx, 16, X::Avx},            // AMD only
    {TBM, "TBM", kExt1, 0, R::Ecx, 21, X::None},             // AMD only
    // ---- CPUID.80000001H:EDX
    {NX, "NX", kExt1, 0, R::Edx, 20, X::None},               // Execute Disable
    {PAGE1GB, "PAGE1GB", kExt1, 0, R::Edx, 26, X::None},
    {RDTSCP, "RDTSCP", kExt1, 0, R::Edx, 27, X::None},
    {LM, "LM", kExt1, 0, R::Edx, 29, X::None},               // Intel 64 / long mode
    // ---- CPUID.80000007H:EDX
    {INVARIANT_TSC, "INVARIANT_TSC", kExt7, 0, R::Edx, 8, X::None},
};
static_assert(std::size(kTable) == kFeatureCount, "feature table must have one row per Feature");

constexpr bool table_in_enum_order() {
  for (size_t i = 0; i < std::size(kTable); ++i)
    if (static_cast<size_t>(kTable[i].id) != i) return false;
  return true;
}
static_assert(table_in_enum_order(), "feature table rows must follow enum order");

// XCR0 state-component bits (Intel SDM Vol. 1, 13.1 "XSAVE-Supported Features and State-Component Bitmaps").
constexpr uint64_t kXcr0Sse = 1ull << 1;
constexpr uint64_t kXcr0Avx = 1ull << 2;       // YMM upper halves
constexpr uint64_t kXcr0Opmask = 1ull << 5;    // k0-k7
constexpr uint64_t kXcr0ZmmHi256 = 1ull << 6;  // upper 256 bits of ZMM0-15
constexpr uint64_t kXcr0Hi16Zmm = 1ull << 7;   // ZMM16-31
constexpr uint64_t kXcr0TileCfg = 1ull << 17;
constexpr uint64_t kXcr0TileData = 1ull << 18;
constexpr uint64_t kXcr0Apx = 1ull << 19;      // APX extended GPRs (R16-R31)

uint32_t reg_of(const CpuidRegs& r, CpuReg which) {
  switch (which) {
    case CpuReg::Eax: return r.eax;
    case CpuReg::Ebx: return r.ebx;
    case CpuReg::Ecx: return r.ecx;
    default: return r.edx;
  }
}

std::string trim(std::string s) {
  const auto b = s.find_first_not_of(" \t");
  if (b == std::string::npos) return {};
  const auto e = s.find_last_not_of(" \t");
  return s.substr(b, e - b + 1);
}

void query_core_types(HostIsa& isa) {
  const Topology& topo = system_topology();
  isa.core_types.clear();
  if (isa.max_basic_leaf < 0x1A) return;
  // A dedicated helper thread is hard-pinned to each logical processor in turn so the caller's affinity is never
  // touched; ScopedPin restores the helper's previous affinity/CPU sets after each step.
  std::thread helper([&] {
    for (const CpuSet& cs : topo.cpu_sets) {
      LogicalCoreType lt;
      lt.cpu_set_id = cs.id;
      lt.group = cs.group;
      lt.logical_processor_index = cs.logical_processor_index;
      lt.efficiency_class = cs.efficiency_class;
      ScopedPin pin(cs);
      if (pin.pinned()) {
        const CpuidRegs r = cpuid(0x1A, 0);
        // Re-check placement after CPUID so a migration in between cannot attribute the value to the wrong LP.
        uint16_t g;
        uint8_t n;
        current_processor(g, n);
        if (g == cs.group && n == cs.logical_processor_index) {
          lt.measured = true;
          lt.core_type = static_cast<uint8_t>(r.eax >> 24);
          lt.native_model_id = r.eax & 0x00FFFFFFu;
        }
      }
      isa.core_types.push_back(lt);
    }
  });
  helper.join();
}

}  // namespace

std::span<const FeatureInfo> feature_table() { return kTable; }

const char* feature_name(Feature f) {
  const size_t i = static_cast<size_t>(f);
  return i < kFeatureCount ? kTable[i].name : "?";
}

CpuidRegs cpuid(uint32_t leaf, uint32_t subleaf) {
  int r[4] = {};
  __cpuidex(r, static_cast<int>(leaf), static_cast<int>(subleaf));
  return {static_cast<uint32_t>(r[0]), static_cast<uint32_t>(r[1]), static_cast<uint32_t>(r[2]),
          static_cast<uint32_t>(r[3])};
}

std::vector<std::string> HostIsa::supported_feature_names() const {
  std::vector<std::string> out;
  for (const auto& fi : kTable)
    if (usable[static_cast<size_t>(fi.id)]) out.emplace_back(fi.name);
  return out;
}

HostIsa query_host_isa(bool per_processor_core_types) {
  HostIsa isa;
  const CpuidRegs l0 = cpuid(0);
  isa.max_basic_leaf = l0.eax;
  char vendor[13] = {};
  std::memcpy(vendor + 0, &l0.ebx, 4);  // vendor string order is EBX, EDX, ECX
  std::memcpy(vendor + 4, &l0.edx, 4);
  std::memcpy(vendor + 8, &l0.ecx, 4);
  isa.vendor = vendor;

  isa.max_extended_leaf = cpuid(0x80000000u).eax;
  if (isa.max_extended_leaf >= 0x80000004u) {
    char brand[49] = {};
    for (uint32_t i = 0; i < 3; ++i) {
      const CpuidRegs r = cpuid(0x80000002u + i);
      std::memcpy(brand + i * 16 + 0, &r.eax, 4);
      std::memcpy(brand + i * 16 + 4, &r.ebx, 4);
      std::memcpy(brand + i * 16 + 8, &r.ecx, 4);
      std::memcpy(brand + i * 16 + 12, &r.edx, 4);
    }
    isa.brand = trim(brand);
  }

  // Leaf 01H EAX signature (SDM Figure 3-6 "Version Information Returned by CPUID in EAX").
  if (isa.max_basic_leaf >= 1) {
    isa.leaf1 = cpuid(1);
    const uint32_t a = isa.leaf1.eax;
    isa.signature = a;
    isa.stepping = a & 0xF;
    isa.base_model = (a >> 4) & 0xF;
    isa.base_family = (a >> 8) & 0xF;
    isa.processor_type = (a >> 12) & 0x3;
    isa.extended_model = (a >> 16) & 0xF;
    isa.extended_family = (a >> 20) & 0xFF;
    // SDM: "IF Family_ID != 0FH THEN DisplayFamily = Family_ID; ELSE DisplayFamily = Extended_Family_ID + Family_ID;
    //       IF (Family_ID = 06H or Family_ID = 0FH) THEN DisplayModel = (Extended_Model_ID << 4) + Model_ID;
    //       ELSE DisplayModel = Model_ID".
    isa.display_family = isa.base_family == 0xF ? isa.base_family + isa.extended_family : isa.base_family;
    isa.display_model = (isa.base_family == 0x6 || isa.base_family == 0xF) ? (isa.extended_model << 4) + isa.base_model
                                                                            : isa.base_model;
  }
  if (isa.max_basic_leaf >= 7) {
    isa.leaf7_0 = cpuid(7, 0);
    isa.max_leaf7_subleaf = isa.leaf7_0.eax;
    if (isa.max_leaf7_subleaf >= 1) isa.leaf7_1 = cpuid(7, 1);
  }
  CpuidRegs leafD1;
  if (isa.max_basic_leaf >= 0xD) leafD1 = cpuid(0xD, 1);
  if (isa.max_extended_leaf >= kExt1) isa.ext1 = cpuid(kExt1);
  CpuidRegs ext7;
  if (isa.max_extended_leaf >= kExt7) ext7 = cpuid(kExt7);

  for (const auto& fi : kTable) {
    const CpuidRegs* src = nullptr;
    if (fi.leaf == 1) src = &isa.leaf1;
    else if (fi.leaf == 7 && fi.subleaf == 0) src = &isa.leaf7_0;
    else if (fi.leaf == 7 && fi.subleaf == 1) src = &isa.leaf7_1;  // zero if sub-leaf 1 is not enumerated
    else if (fi.leaf == 0xD && fi.subleaf == 1) src = &leafD1;
    else if (fi.leaf == kExt1) src = &isa.ext1;
    else if (fi.leaf == kExt7) src = &ext7;
    isa.cpuid_bits[static_cast<size_t>(fi.id)] = src && ((reg_of(*src, fi.reg) >> fi.bit) & 1u);
  }

  isa.hybrid = isa.cpuid_has(HYBRID);
  isa.osxsave = isa.cpuid_has(OSXSAVE);
  // XGETBV is only legal when CR4.OSXSAVE is set, which CPUID.01H:ECX.OSXSAVE[27] reflects.
  if (isa.osxsave) isa.xcr0 = _xgetbv(0);
  isa.os_avx = (isa.xcr0 & (kXcr0Sse | kXcr0Avx)) == (kXcr0Sse | kXcr0Avx);
  const uint64_t avx512_mask = kXcr0Sse | kXcr0Avx | kXcr0Opmask | kXcr0ZmmHi256 | kXcr0Hi16Zmm;
  isa.os_avx512 = (isa.xcr0 & avx512_mask) == avx512_mask;
  isa.os_amx = (isa.xcr0 & (kXcr0TileCfg | kXcr0TileData)) == (kXcr0TileCfg | kXcr0TileData);
  if (isa.cpuid_has(AVX10) && isa.max_basic_leaf >= 0x24) isa.avx10_version = cpuid(0x24, 0).ebx & 0xFF;

  for (const auto& fi : kTable) {
    bool ok = isa.cpuid_bits[static_cast<size_t>(fi.id)];
    switch (fi.xstate) {
      case X::Avx: ok = ok && isa.os_avx; break;
      case X::Avx512: ok = ok && isa.os_avx512; break;
      case X::Amx: ok = ok && isa.os_amx; break;
      default: break;
    }
    if (fi.id == APX_F) ok = ok && (isa.xcr0 & kXcr0Apx) != 0;
    isa.usable[static_cast<size_t>(fi.id)] = ok;
  }

  if (per_processor_core_types && isa.hybrid) query_core_types(isa);
  return isa;
}

const HostIsa& host_isa() {
  static const HostIsa isa = query_host_isa(true);
  return isa;
}

const char* core_type_name(uint8_t t) {
  switch (t) {
    case kCoreTypeAtom: return "atom";
    case kCoreTypeCore: return "core";
    case 0: return "none";
    default: return "reserved";
  }
}

json::Value to_json(const HostIsa& isa) {
  auto hex = [](uint64_t v) {
    char b[24];
    std::snprintf(b, sizeof b, "0x%llx", static_cast<unsigned long long>(v));
    return std::string(b);
  };
  json::Value v;
  v["vendor"] = isa.vendor;
  v["brand"] = isa.brand;
  v["max_basic_leaf"] = hex(isa.max_basic_leaf);
  v["max_extended_leaf"] = hex(isa.max_extended_leaf);
  v["signature"] = hex(isa.signature);
  v["family"] = isa.display_family;
  v["model"] = isa.display_model;
  v["model_hex"] = hex(isa.display_model);
  v["stepping"] = isa.stepping;
  v["base_family"] = isa.base_family;
  v["base_model"] = isa.base_model;
  v["extended_family"] = isa.extended_family;
  v["extended_model"] = isa.extended_model;
  v["hybrid"] = isa.hybrid;
  v["osxsave"] = isa.osxsave;
  v["xcr0"] = hex(isa.xcr0);
  v["os_avx"] = isa.os_avx;
  v["os_avx512"] = isa.os_avx512;
  v["os_amx"] = isa.os_amx;
  if (isa.avx10_version) v["avx10_version"] = isa.avx10_version;
  json::Value names = json::Value::array();
  for (const auto& n : isa.supported_feature_names()) names.push(n);
  v["features"] = std::move(names);
  json::Value raw_only = json::Value::array();  // advertised by CPUID but not usable (OS state missing)
  for (const auto& fi : feature_table())
    if (isa.cpuid_has(fi.id) && !isa.has(fi.id)) raw_only.push(fi.name);
  v["cpuid_only_features"] = std::move(raw_only);
  auto regs = [&](const CpuidRegs& r) {
    json::Value j;
    j["eax"] = hex(r.eax);
    j["ebx"] = hex(r.ebx);
    j["ecx"] = hex(r.ecx);
    j["edx"] = hex(r.edx);
    return j;
  };
  v["raw"]["leaf_01"] = regs(isa.leaf1);
  v["raw"]["leaf_07_0"] = regs(isa.leaf7_0);
  v["raw"]["leaf_07_1"] = regs(isa.leaf7_1);
  v["raw"]["leaf_80000001"] = regs(isa.ext1);
  json::Value ct = json::Value::array();
  for (const auto& c : isa.core_types) {
    json::Value j;
    j["cpu_set_id"] = c.cpu_set_id;
    j["group"] = c.group;
    j["logical_processor_index"] = c.logical_processor_index;
    j["efficiency_class"] = c.efficiency_class;
    j["measured"] = c.measured;
    j["core_type"] = core_type_name(c.core_type);
    j["core_type_raw"] = hex(c.core_type);
    j["native_model_id"] = hex(c.native_model_id);
    ct.push(std::move(j));
  }
  v["core_types"] = std::move(ct);
  return v;
}

}  // namespace vi::runtime
