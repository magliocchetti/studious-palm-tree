#pragma once
// Host ISA discovery via CPUID/XGETBV.
//
// Every feature is described by (leaf, subleaf, register, bit) in feature_table(); the bit positions are cited from
// the Intel SDM Vol. 2A "CPUID-CPU Identification" (Tables 3-8 / 3-10 and the leaf 07H sub-leaf 1 descriptions,
// plus the Intel ISE reference for AVX10/APX) and the AMD APM Vol. 3 Appendix E (CPUID Fn8000_0001_ECX/EDX).
//
// "cpuid" = the CPU advertises the instruction set. "usable" = advertised AND the OS has enabled the register state
// it needs in XCR0 (AVX: XCR0[2:1]=11b; AVX-512: XCR0[7:5,2:1]; AMX: XCR0[18:17]). Consumers (recompiler compat
// scanner, code generators) must use the usable set: supported_feature_names() / has().
#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "vi/core/json.h"

namespace vi::runtime {

enum class CpuReg : uint8_t { Eax, Ebx, Ecx, Edx };

// Register state the OS must enable (XCR0) before the feature can be executed.
enum class XState : uint8_t { None, Avx, Avx512, Amx };

enum class Feature : uint16_t {
  // CPUID.01H:EDX
  SSE, SSE2,
  // CPUID.01H:ECX
  SSE3, PCLMULQDQ, SSSE3, FMA, CX16, SSE4_1, SSE4_2, MOVBE, POPCNT, AES, XSAVE, OSXSAVE, AVX, F16C, RDRAND,
  // CPUID.(07H,0):EBX
  FSGSBASE, BMI1, HLE, AVX2, BMI2, ERMS, RTM, AVX512F, AVX512DQ, RDSEED, ADX, AVX512_IFMA, CLFLUSHOPT, CLWB,
  AVX512PF, AVX512ER, AVX512CD, SHA, AVX512BW, AVX512VL,
  // CPUID.(07H,0):ECX
  PREFETCHWT1, AVX512_VBMI, WAITPKG, AVX512_VBMI2, GFNI, VAES, VPCLMULQDQ, AVX512_VNNI, AVX512_BITALG,
  AVX512_VPOPCNTDQ, RDPID, CLDEMOTE, MOVDIRI, MOVDIR64B,
  // CPUID.(07H,0):EDX
  AVX512_4VNNIW, AVX512_4FMAPS, FSRM, AVX512_VP2INTERSECT, SERIALIZE, HYBRID, AMX_BF16, AVX512_FP16, AMX_TILE,
  AMX_INT8,
  // CPUID.(07H,1):EAX
  SHA512, SM3, SM4, AVX_VNNI, AVX512_BF16, CMPCCXADD, FZLRM, FSRS, FSRCS, AMX_FP16, AVX_IFMA,
  // CPUID.(07H,1):EDX
  AVX_VNNI_INT8, AVX_NE_CONVERT, AMX_COMPLEX, AVX_VNNI_INT16, PREFETCHI, AVX10, APX_F,
  // CPUID.(0DH,1):EAX
  XSAVEOPT, XSAVEC, XSAVES,
  // CPUID.80000001H:ECX
  LAHF_SAHF, LZCNT, ABM, SSE4A, PREFETCHW, XOP, FMA4, TBM,
  // CPUID.80000001H:EDX
  NX, PAGE1GB, RDTSCP, LM,
  // CPUID.80000007H:EDX
  INVARIANT_TSC,
  Count
};
inline constexpr size_t kFeatureCount = static_cast<size_t>(Feature::Count);

struct FeatureInfo {
  Feature id;
  const char* name;
  uint32_t leaf;
  uint32_t subleaf;
  CpuReg reg;
  uint8_t bit;
  XState xstate;
};

// One row per Feature, in enum order.
std::span<const FeatureInfo> feature_table();
const char* feature_name(Feature f);

// Leaf 1AH core type (EAX[31:24]) as defined by the Intel SDM.
inline constexpr uint8_t kCoreTypeAtom = 0x20;  // Intel Atom (E-core)
inline constexpr uint8_t kCoreTypeCore = 0x40;  // Intel Core (P-core)

struct LogicalCoreType {
  uint32_t cpu_set_id = 0;
  uint16_t group = 0;
  uint8_t logical_processor_index = 0;
  uint8_t efficiency_class = 0;
  bool measured = false;        // true if the thread was verified to be executing on this processor
  uint8_t core_type = 0;        // CPUID.1AH:EAX[31:24]
  uint32_t native_model_id = 0; // CPUID.1AH:EAX[23:0]
};

struct CpuidRegs {
  uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
};

struct HostIsa {
  std::string vendor;           // e.g. "GenuineIntel"
  std::string brand;            // CPUID.80000002H-80000004H, trimmed
  uint32_t max_basic_leaf = 0;
  uint32_t max_extended_leaf = 0;
  uint32_t max_leaf7_subleaf = 0;
  uint32_t signature = 0;       // CPUID.01H:EAX
  uint32_t stepping = 0;        // EAX[3:0]
  uint32_t base_model = 0;      // EAX[7:4]
  uint32_t base_family = 0;     // EAX[11:8]
  uint32_t processor_type = 0;  // EAX[13:12]
  uint32_t extended_model = 0;  // EAX[19:16]
  uint32_t extended_family = 0; // EAX[27:20]
  uint32_t display_family = 0;  // SDM: base_family (+ extended_family if base_family == 0FH)
  uint32_t display_model = 0;   // SDM: base_model (+ extended_model << 4 if base_family is 06H or 0FH)
  bool hybrid = false;          // CPUID.(07H,0):EDX[15]
  uint32_t avx10_version = 0;   // CPUID.(24H,0):EBX[7:0] when AVX10 is enumerated
  bool osxsave = false;         // CPUID.01H:ECX[27]: OS uses XSAVE and XGETBV is available
  uint64_t xcr0 = 0;            // XGETBV(0) if osxsave
  bool os_avx = false;          // XCR0[2:1] == 11b (SSE + AVX state)
  bool os_avx512 = false;       // XCR0[7:5] == 111b and XCR0[2:1] == 11b (opmask, ZMM_Hi256, Hi16_ZMM)
  bool os_amx = false;          // XCR0[18:17] == 11b (XTILECFG, XTILEDATA)
  std::array<bool, kFeatureCount> cpuid_bits{};
  std::array<bool, kFeatureCount> usable{};
  CpuidRegs leaf1, leaf7_0, leaf7_1, ext1;
  std::vector<LogicalCoreType> core_types;  // filled when per-processor enumeration was requested

  bool has(Feature f) const { return usable[static_cast<size_t>(f)]; }
  bool cpuid_has(Feature f) const { return cpuid_bits[static_cast<size_t>(f)]; }
  // Names of every usable feature, in table order (stable, consumed by the recompiler compat scanner).
  std::vector<std::string> supported_feature_names() const;
};

CpuidRegs cpuid(uint32_t leaf, uint32_t subleaf = 0);

// Queries CPUID on the calling thread. If per_processor_core_types is set, CPUID leaf 1AH is additionally executed on
// every logical processor by hard-pinning a short-lived helper thread to each CPU set in turn (the helper's affinity
// is restored after every step; the caller's thread is never re-pinned).
HostIsa query_host_isa(bool per_processor_core_types = true);
// Cached process-wide result (with per-processor core types).
const HostIsa& host_isa();

const char* core_type_name(uint8_t core_type);
json::Value to_json(const HostIsa& isa);

}  // namespace vi::runtime
