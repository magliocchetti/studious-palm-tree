#pragma once
// ISA compatibility scanner: classifies guest instructions that (a) need an ISA feature the host lacks
// (guest = Zen 2-class code, host = Lunar Lake: no SSE4a/XOP/FMA4/TBM/AVX-512/AMX/CLZERO/RDPRU/
// MONITORX/SVM) and (b) are semantic hazards regardless of host support (SYSCALL/SYSENTER/INT n, CPUID,
// RDTSC/RDTSCP, RDPID, XGETBV/XSETBV, privileged instructions, FS/GS-relative TLS accesses, ...).
//
// Host feature names are lowercase strings; '-', '.' and ' ' normalize to '_' (so "sse4.1", "SSE4_1"
// and "sse4-1" are the same feature); vi::runtime::HostIsa::supported_feature_names() can be passed
// as-is (aliases: CMPXCHG16B->cx16, LAHF_SAHF->lahf_lm, PREFETCHW->3dnowprefetch, ABM->lzcnt). The
// x86-64 baseline (x87 cmov cx8 mmx fxsr sse sse2 syscall lm) is always considered present.
// Canonical names used by this scanner:
//   x87 mmx cmov cx16 lahf_lm fxsr sse sse2 sse3 ssse3 sse4_1 sse4_2 sse4a popcnt lzcnt movbe aes pclmulqdq
//   avx avx2 fma fma4 xop tbm f16c bmi1 bmi2 adx sha sha512 sm3 sm4 gfni vaes vpclmulqdq rdrand rdseed
//   rdpid rdtscp fsgsbase xsave xsavec xsaveopt xsaves clflushopt clwb movdiri movdir64b waitpkg serialize
//   hreset uintr enqcmd keylocker pku rtm tsxldtrk prefetchwt1 rao_int pbndkb msrlist wrmsrns cet_ss
//   avx_vnni avx_ifma avx_vnni_int8 avx_vnni_int16 avx_ne_convert avx512f avx512vl avx512bw avx512dq
//   avx512cd avx512er avx512pf avx512_4fmaps avx512_4vnniw avx512_bf16 avx512_bitalg avx512_fp16
//   avx512_ifma avx512_vbmi avx512_vbmi2 avx512_vnni avx512_vp2intersect avx512_vpopcntdq amx_tile
//   amx_int8 amx_bf16 amx_fp16 clzero rdpru monitorx monitor svm sev_snp invlpgb mcommit lwp 3dnow
//   3dnowprefetch sgx smx vmx pconfig pt tdx invpcid padlock knc
// Semantic-hazard classes (Finding::feature when kind == SemanticHazard):
//   syscall int breakpoint cpuid rdtsc rdtscp rdpid xgetbv xsetbv rdpmc fsgsbase privileged tls_segment
//   vendor-approx-reciprocal (RCPPS/RCPSS/RSQRTPS/RSQRTSS and their VEX forms VRCPPS/VRCPSS/VRSQRTPS/VRSQRTSS:
//   they execute on the host but the approximation tables differ between vendors, so results are not
//   bit-identical to the guest CPU's; vi/recomp/patcher.h replaces them with a deterministic IEEE model)
#include <cstdint>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/decoder.h"
#include "vi/recomp/image.h"
#include "vi/recomp/result.h"

namespace vi::recomp {

class HostFeatures {
 public:
  HostFeatures() = default;
  explicit HostFeatures(const std::vector<std::string>& names);

  // CPUID/XGETBV of the running machine (features the OS has not enabled in XCR0 are omitted).
  static HostFeatures detect();
  // Accepts: ["avx2", ...] | {"features": [...] | {"avx2": true, ...}} | {"host_isa"/"isa"/"host_features": ...}
  //        | {"avx2": true, "sse4a": false, ...}
  static Result<HostFeatures> from_json_text(std::string_view text);
  static Result<HostFeatures> from_json_file(const std::string& path);

  static std::string normalize(std::string_view name);
  bool has(std::string_view name) const;
  void add(std::string_view name);
  void remove(std::string_view name);
  const std::set<std::string>& names() const { return names_; }
  json::Value to_json() const;

 private:
  std::set<std::string> names_;
};

enum class FindingKind : uint8_t { MissingFeature, SemanticHazard };
enum class Strategy : uint8_t { InlineRewrite, TrampolinePatch, TrapAndEmulate, HleDispatch, Virtualize };
enum class Severity : uint8_t { Info, Warning, Error };  // Error = faults on this host as-is
std::string_view to_string(FindingKind k);
std::string_view to_string(Strategy s);  // "inline-rewrite" | "trampoline-patch" | "trap-and-emulate(VEH)" | ...
std::string_view to_string(Severity s);

struct Finding {
  uint64_t address = 0;
  std::vector<uint8_t> bytes;
  std::string mnemonic;
  std::string text;  // Intel syntax
  std::string isa_set, isa_ext, category;
  FindingKind kind = FindingKind::SemanticHazard;
  std::string feature;  // missing host feature, or hazard class ("cpuid", "rdtsc", "syscall", "privileged", ...)
  std::string reason;
  Strategy strategy = Strategy::TrapAndEmulate;
  Severity severity = Severity::Warning;
  uint64_t function = 0;  // containing function entry (CFG scans), 0 otherwise
};

// Features the instruction needs beyond baseline x86-64 (from the Zydis ISA set/extension).
std::vector<std::string> required_features(const Insn& insn);

// 0..n findings for one decoded instruction (an instruction can be both missing and a hazard).
std::vector<Finding> classify(const Insn& insn, const HostFeatures& host);

struct ScanReport {
  std::vector<Finding> findings;
  uint64_t instructions_scanned = 0;
  uint64_t undecodable_bytes = 0;  // linear sweeps only
  std::string mode;                // "cfg" | "linear" | "bytes"
  HostFeatures host;
};

ScanReport scan_bytes(std::span<const uint8_t> code, uint64_t base_address, const HostFeatures& host);
ScanReport scan_image_linear(const Image& img, const HostFeatures& host);
ScanReport scan_program(const Image& img, const Program& prog, const HostFeatures& host);
json::Value scan_to_json(const ScanReport& r);

}  // namespace vi::recomp
