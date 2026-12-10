#include "vi/recomp/compat.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>

namespace vi::recomp {

std::string_view to_string(FindingKind k) {
  return k == FindingKind::MissingFeature ? "missing-feature" : "semantic-hazard";
}

std::string_view to_string(Strategy s) {
  switch (s) {
    case Strategy::InlineRewrite: return "inline-rewrite";
    case Strategy::TrampolinePatch: return "trampoline-patch";
    case Strategy::TrapAndEmulate: return "trap-and-emulate(VEH)";
    case Strategy::HleDispatch: return "hle-dispatch";
    case Strategy::Virtualize: return "virtualize";
  }
  return "?";
}

std::string_view to_string(Severity s) {
  switch (s) {
    case Severity::Info: return "info";
    case Severity::Warning: return "warning";
    case Severity::Error: return "error";
  }
  return "?";
}

std::vector<std::string> required_features(const Insn& in) {
  using V = std::vector<std::string>;
  const ZydisMnemonic m = in.mnemonic;
  switch (in.isa_set) {
    // ---- AMD-only extensions (absent on Lunar Lake) ----
    case ZYDIS_ISA_SET_SSE4A: return {"sse4a"};
    case ZYDIS_ISA_SET_XOP: return {"xop"};
    case ZYDIS_ISA_SET_FMA4: return {"fma4"};
    case ZYDIS_ISA_SET_TBM: return {"tbm"};
    case ZYDIS_ISA_SET_LWP: return {"lwp"};
    case ZYDIS_ISA_SET_AMD3DNOW: return in.isa_ext == ZYDIS_ISA_EXT_AMD3DNOW_PREFETCH ? V{"3dnowprefetch"} : V{"3dnow"};
    case ZYDIS_ISA_SET_CLZERO: return {"clzero"};
    case ZYDIS_ISA_SET_RDPRU: return {"rdpru"};
    case ZYDIS_ISA_SET_MONITORX: return {"monitorx"};
    case ZYDIS_ISA_SET_SVM: return {"svm"};
    case ZYDIS_ISA_SET_SNP: return {"sev_snp"};
    case ZYDIS_ISA_SET_AMD_INVLPGB: return {"invlpgb"};
    case ZYDIS_ISA_SET_MCOMMIT: return {"mcommit"};
    // ---- AVX-512 (128/256-bit forms additionally need AVX512VL) ----
    case ZYDIS_ISA_SET_AVX512F_128: case ZYDIS_ISA_SET_AVX512F_256: return {"avx512f", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512F_128N: case ZYDIS_ISA_SET_AVX512F_512: case ZYDIS_ISA_SET_AVX512F_KOP:
    case ZYDIS_ISA_SET_AVX512F_SCALAR: return {"avx512f"};
    case ZYDIS_ISA_SET_AVX512BW_128: case ZYDIS_ISA_SET_AVX512BW_256: return {"avx512bw", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512BW_128N: case ZYDIS_ISA_SET_AVX512BW_512: case ZYDIS_ISA_SET_AVX512BW_KOP:
      return {"avx512bw"};
    case ZYDIS_ISA_SET_AVX512CD_128: case ZYDIS_ISA_SET_AVX512CD_256: return {"avx512cd", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512CD_512: return {"avx512cd"};
    case ZYDIS_ISA_SET_AVX512DQ_128: case ZYDIS_ISA_SET_AVX512DQ_256: return {"avx512dq", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512DQ_128N: case ZYDIS_ISA_SET_AVX512DQ_512: case ZYDIS_ISA_SET_AVX512DQ_KOP:
    case ZYDIS_ISA_SET_AVX512DQ_SCALAR: return {"avx512dq"};
    case ZYDIS_ISA_SET_AVX512ER_512: case ZYDIS_ISA_SET_AVX512ER_SCALAR: return {"avx512er"};
    case ZYDIS_ISA_SET_AVX512PF_512: return {"avx512pf"};
    case ZYDIS_ISA_SET_AVX512_4FMAPS_512: case ZYDIS_ISA_SET_AVX512_4FMAPS_SCALAR: return {"avx512_4fmaps"};
    case ZYDIS_ISA_SET_AVX512_4VNNIW_512: return {"avx512_4vnniw"};
    case ZYDIS_ISA_SET_AVX512_BF16_128: case ZYDIS_ISA_SET_AVX512_BF16_256: return {"avx512_bf16", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_BF16_512: return {"avx512_bf16"};
    case ZYDIS_ISA_SET_AVX512_BITALG_128: case ZYDIS_ISA_SET_AVX512_BITALG_256: return {"avx512_bitalg", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_BITALG_512: return {"avx512_bitalg"};
    case ZYDIS_ISA_SET_AVX512_FP16_128: case ZYDIS_ISA_SET_AVX512_FP16_256: return {"avx512_fp16", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_FP16_128N: case ZYDIS_ISA_SET_AVX512_FP16_512: case ZYDIS_ISA_SET_AVX512_FP16_SCALAR:
      return {"avx512_fp16"};
    case ZYDIS_ISA_SET_AVX512_GFNI_128: case ZYDIS_ISA_SET_AVX512_GFNI_256: return {"gfni", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_GFNI_512: return {"gfni", "avx512f"};
    case ZYDIS_ISA_SET_AVX512_IFMA_128: case ZYDIS_ISA_SET_AVX512_IFMA_256: return {"avx512_ifma", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_IFMA_512: return {"avx512_ifma"};
    case ZYDIS_ISA_SET_AVX512_VAES_128: case ZYDIS_ISA_SET_AVX512_VAES_256: return {"vaes", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_VAES_512: return {"vaes", "avx512f"};
    case ZYDIS_ISA_SET_AVX512_VBMI2_128: case ZYDIS_ISA_SET_AVX512_VBMI2_256: return {"avx512_vbmi2", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_VBMI2_512: return {"avx512_vbmi2"};
    case ZYDIS_ISA_SET_AVX512_VBMI_128: case ZYDIS_ISA_SET_AVX512_VBMI_256: return {"avx512_vbmi", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_VBMI_512: return {"avx512_vbmi"};
    case ZYDIS_ISA_SET_AVX512_VNNI_128: case ZYDIS_ISA_SET_AVX512_VNNI_256: return {"avx512_vnni", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_VNNI_512: return {"avx512_vnni"};
    case ZYDIS_ISA_SET_AVX512_VP2INTERSECT_128: case ZYDIS_ISA_SET_AVX512_VP2INTERSECT_256:
      return {"avx512_vp2intersect", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_VP2INTERSECT_512: return {"avx512_vp2intersect"};
    case ZYDIS_ISA_SET_AVX512_VPCLMULQDQ_128: case ZYDIS_ISA_SET_AVX512_VPCLMULQDQ_256:
      return {"vpclmulqdq", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_VPCLMULQDQ_512: return {"vpclmulqdq", "avx512f"};
    case ZYDIS_ISA_SET_AVX512_VPOPCNTDQ_128: case ZYDIS_ISA_SET_AVX512_VPOPCNTDQ_256:
      return {"avx512_vpopcntdq", "avx512vl"};
    case ZYDIS_ISA_SET_AVX512_VPOPCNTDQ_512: return {"avx512_vpopcntdq"};
    // ---- AMX ----
    case ZYDIS_ISA_SET_AMX_TILE: return {"amx_tile"};
    case ZYDIS_ISA_SET_AMX_INT8: return {"amx_int8"};
    case ZYDIS_ISA_SET_AMX_BF16: return {"amx_bf16"};
    case ZYDIS_ISA_SET_AMX_FP16: return {"amx_fp16"};
    // ---- VEX-era / misc extensions ----
    case ZYDIS_ISA_SET_AVX: return {"avx"};
    case ZYDIS_ISA_SET_AVX2: case ZYDIS_ISA_SET_AVX2GATHER: return {"avx2"};
    case ZYDIS_ISA_SET_FMA: return {"fma"};
    case ZYDIS_ISA_SET_F16C: return {"f16c"};
    case ZYDIS_ISA_SET_AVXAES: return {"avx", "aes"};
    case ZYDIS_ISA_SET_AVX_GFNI: return {"avx", "gfni"};
    case ZYDIS_ISA_SET_AVX_VNNI: return {"avx_vnni"};
    case ZYDIS_ISA_SET_AVX_IFMA: return {"avx_ifma"};
    case ZYDIS_ISA_SET_AVX_VNNI_INT8: return {"avx_vnni_int8"};
    case ZYDIS_ISA_SET_AVX_VNNI_INT16: return {"avx_vnni_int16"};
    case ZYDIS_ISA_SET_AVX_NE_CONVERT: return {"avx_ne_convert"};
    case ZYDIS_ISA_SET_VAES: return {"vaes"};
    case ZYDIS_ISA_SET_VPCLMULQDQ: return {"vpclmulqdq"};
    case ZYDIS_ISA_SET_GFNI: return {"gfni"};
    case ZYDIS_ISA_SET_BMI1: return {"bmi1"};
    case ZYDIS_ISA_SET_BMI2: return {"bmi2"};
    case ZYDIS_ISA_SET_LZCNT: return {"lzcnt"};
    case ZYDIS_ISA_SET_POPCNT: return {"popcnt"};
    case ZYDIS_ISA_SET_MOVBE: return {"movbe"};
    case ZYDIS_ISA_SET_ADOX_ADCX: return {"adx"};
    case ZYDIS_ISA_SET_AES: return {"aes"};
    case ZYDIS_ISA_SET_PCLMULQDQ: return {"pclmulqdq"};
    case ZYDIS_ISA_SET_SHA: return {"sha"};
    case ZYDIS_ISA_SET_SHA512: return {"sha512"};
    case ZYDIS_ISA_SET_SM3: return {"sm3"};
    case ZYDIS_ISA_SET_SM4: return {"sm4"};
    case ZYDIS_ISA_SET_SSE: case ZYDIS_ISA_SET_SSEMXCSR: case ZYDIS_ISA_SET_SSE_PREFETCH: return {"sse"};
    case ZYDIS_ISA_SET_SSE2: case ZYDIS_ISA_SET_SSE2MMX: return {"sse2"};
    case ZYDIS_ISA_SET_SSE3: case ZYDIS_ISA_SET_SSE3X87: return {"sse3"};
    case ZYDIS_ISA_SET_SSSE3: case ZYDIS_ISA_SET_SSSE3MMX: return {"ssse3"};
    case ZYDIS_ISA_SET_SSE4: return {"sse4_1"};
    case ZYDIS_ISA_SET_SSE42: return {"sse4_2"};
    case ZYDIS_ISA_SET_CMOV: return {"cmov"};
    case ZYDIS_ISA_SET_FCMOV: return {"x87", "cmov"};
    case ZYDIS_ISA_SET_FCOMI: case ZYDIS_ISA_SET_X87: return {"x87"};
    case ZYDIS_ISA_SET_CMPXCHG16B: return {"cx16"};
    case ZYDIS_ISA_SET_LAHF: return {"lahf_lm"};
    case ZYDIS_ISA_SET_FXSAVE: case ZYDIS_ISA_SET_FXSAVE64: return {"fxsr"};
    case ZYDIS_ISA_SET_PENTIUMMMX: return {"mmx"};
    case ZYDIS_ISA_SET_RDRAND: return {"rdrand"};
    case ZYDIS_ISA_SET_RDSEED: return {"rdseed"};
    case ZYDIS_ISA_SET_RDPID: return {"rdpid"};
    case ZYDIS_ISA_SET_RDTSCP: return {"rdtscp"};
    case ZYDIS_ISA_SET_RDWRFSGS: return {"fsgsbase"};
    case ZYDIS_ISA_SET_XSAVE: return {"xsave"};
    case ZYDIS_ISA_SET_XSAVEC: return {"xsavec"};
    case ZYDIS_ISA_SET_XSAVEOPT: return {"xsaveopt"};
    case ZYDIS_ISA_SET_XSAVES: return {"xsaves"};
    case ZYDIS_ISA_SET_CLFLUSHOPT: return {"clflushopt"};
    case ZYDIS_ISA_SET_CLWB: return {"clwb"};
    case ZYDIS_ISA_SET_MOVDIR: return m == ZYDIS_MNEMONIC_MOVDIR64B ? V{"movdir64b"} : V{"movdiri"};
    case ZYDIS_ISA_SET_WAITPKG: return {"waitpkg"};
    case ZYDIS_ISA_SET_SERIALIZE: return {"serialize"};
    case ZYDIS_ISA_SET_HRESET: return {"hreset"};
    case ZYDIS_ISA_SET_UINTR: return {"uintr"};
    case ZYDIS_ISA_SET_ENQCMD: return {"enqcmd"};
    case ZYDIS_ISA_SET_KEYLOCKER: case ZYDIS_ISA_SET_KEYLOCKER_WIDE: return {"keylocker"};
    case ZYDIS_ISA_SET_PKU: return {"pku"};
    case ZYDIS_ISA_SET_RTM: return {"rtm"};
    case ZYDIS_ISA_SET_TSX_LDTRK: return {"tsxldtrk"};
    case ZYDIS_ISA_SET_PREFETCHWT1: return {"prefetchwt1"};
    case ZYDIS_ISA_SET_RAO_INT: return {"rao_int"};
    case ZYDIS_ISA_SET_PBNDKB: return {"pbndkb"};
    case ZYDIS_ISA_SET_MSRLIST: return {"msrlist"};
    case ZYDIS_ISA_SET_WRMSRNS: return {"wrmsrns"};
    case ZYDIS_ISA_SET_MONITOR: return {"monitor"};
    case ZYDIS_ISA_SET_SGX: case ZYDIS_ISA_SET_SGX_ENCLV: return {"sgx"};
    case ZYDIS_ISA_SET_SMX: return {"smx"};
    case ZYDIS_ISA_SET_VTX: case ZYDIS_ISA_SET_VMFUNC: return {"vmx"};
    case ZYDIS_ISA_SET_PCONFIG: return {"pconfig"};
    case ZYDIS_ISA_SET_PT: return {"pt"};
    case ZYDIS_ISA_SET_TDX: return {"tdx"};
    case ZYDIS_ISA_SET_INVPCID: return {"invpcid"};
    case ZYDIS_ISA_SET_PADLOCK_ACE: case ZYDIS_ISA_SET_PADLOCK_PHE: case ZYDIS_ISA_SET_PADLOCK_PMM:
    case ZYDIS_ISA_SET_PADLOCK_RNG: return {"padlock"};
    case ZYDIS_ISA_SET_KNCE: case ZYDIS_ISA_SET_KNCJKBR: case ZYDIS_ISA_SET_KNCSTREAM: case ZYDIS_ISA_SET_KNCV:
    case ZYDIS_ISA_SET_KNC_MISC: case ZYDIS_ISA_SET_KNC_PF_HINT: return {"knc"};
    case ZYDIS_ISA_SET_CET:
      // ENDBR*/RDSSP*/INCSSP* live in the hint-NOP space and execute as NOPs without CET.
      if (m == ZYDIS_MNEMONIC_ENDBR32 || m == ZYDIS_MNEMONIC_ENDBR64 || m == ZYDIS_MNEMONIC_RDSSPD ||
          m == ZYDIS_MNEMONIC_RDSSPQ || m == ZYDIS_MNEMONIC_INCSSPD || m == ZYDIS_MNEMONIC_INCSSPQ)
        return {};
      return {"cet_ss"};
    // MPX / CLDEMOTE / PREFETCHI live in the NOP space (no #UD without the feature); base ISA sets
    // (I86..PPRO, LONGMODE, AMD=SYSCALL/SYSRET, PAUSE, CLFSH, FAT_NOP, PREFETCH_NOP, RDPMC, SMAP) need nothing
    // beyond baseline x86-64.
    default: return {};
  }
}

namespace {

Finding make_finding(const Insn& in, FindingKind kind, std::string feature, std::string reason, Strategy s,
                     Severity sev) {
  Finding f;
  f.address = in.address;
  f.bytes.assign(in.bytes.begin(), in.bytes.begin() + in.length);
  f.mnemonic = std::string(in.mnemonic_text());
  f.text = in.text;
  f.isa_set = std::string(in.isa_set_text());
  f.isa_ext = std::string(in.isa_ext_text());
  f.category = std::string(in.category_text());
  f.kind = kind;
  f.feature = std::move(feature);
  f.reason = std::move(reason);
  f.strategy = s;
  f.severity = sev;
  return f;
}

// Patch-site rule (docs/ARCHITECTURE.md §2): >= 5 bytes fits `jmp rel32` to a trampoline in a +-2 GB
// code cave; shorter sites must trap (#UD / int3) and be emulated from a vectored exception handler.
Strategy patch_strategy(const Insn& in) {
  return in.length >= 5 ? Strategy::TrampolinePatch : Strategy::TrapAndEmulate;
}

Strategy missing_feature_strategy(const Insn& in, const std::string& feature) {
  switch (in.mnemonic) {
    // MOVNTSD/MOVNTSS (F2/F3 0F 2B /r) -> MOVSD/MOVSS store (F2/F3 0F 11 /r): same length and operands,
    // only the non-temporal hint is lost -> rewrite the opcode byte in place.
    case ZYDIS_MNEMONIC_MOVNTSD:
    case ZYDIS_MNEMONIC_MOVNTSS: return Strategy::InlineRewrite;
    case ZYDIS_MNEMONIC_RDPRU: return Strategy::Virtualize;  // returns MPERF/APERF: synthesize values
    default: break;
  }
  if (feature.starts_with("amx_")) return Strategy::HleDispatch;  // replace the whole tile kernel
  if (feature == "svm" || feature == "sev_snp" || feature == "invlpgb" || feature == "vmx" || feature == "smx" ||
      feature == "sgx" || feature == "tdx" || feature == "pconfig")
    return Strategy::TrapAndEmulate;
  return patch_strategy(in);
}

void hazard(std::vector<Finding>& out, const Insn& in, const char* cls, std::string reason, Strategy s, Severity sev) {
  out.push_back(make_finding(in, FindingKind::SemanticHazard, cls, std::move(reason), s, sev));
}

}  // namespace

std::vector<Finding> classify(const Insn& in, const HostFeatures& host) {
  std::vector<Finding> out;
  for (const auto& f : required_features(in)) {
    if (host.has(f)) continue;
    std::string reason = "requires '" + f + "' (ISA set " + std::string(in.isa_set_text()) + ", extension " +
                         std::string(in.isa_ext_text()) + ") which the host lacks; executes as #UD";
    out.push_back(make_finding(in, FindingKind::MissingFeature, f, std::move(reason), missing_feature_strategy(in, f),
                               Severity::Error));
    break;  // one missing-feature finding per instruction is enough (all features listed in 'reason' chain)
  }

  switch (in.mnemonic) {
    case ZYDIS_MNEMONIC_SYSCALL:
    case ZYDIS_MNEMONIC_SYSENTER:
      hazard(out, in, "syscall", "direct system call: guest kernel ABI/numbers differ from the host OS",
             Strategy::HleDispatch, Severity::Error);
      break;
    case ZYDIS_MNEMONIC_INT:
      hazard(out, in, "int", "software interrupt int 0x" + [&] {
        char b[8];
        std::snprintf(b, sizeof b, "%02x", in.int_vector);
        return std::string(b);
      }() + ": guest-OS service/trap vector", Strategy::HleDispatch, Severity::Error);
      break;
    case ZYDIS_MNEMONIC_INT3:
    case ZYDIS_MNEMONIC_INT1:
    case ZYDIS_MNEMONIC_INTO:
      hazard(out, in, "breakpoint", "debug trap / breakpoint (often padding); delivered as an exception on the host",
             Strategy::TrapAndEmulate, Severity::Info);
      break;
    case ZYDIS_MNEMONIC_CPUID:
      hazard(out, in, "cpuid", "CPUID must be virtualized to report guest-consistent (Zen 2-class) features/topology",
             Strategy::Virtualize, Severity::Warning);
      break;
    case ZYDIS_MNEMONIC_RDTSC:
      hazard(out, in, "rdtsc", "RDTSC: host TSC frequency/time base differ from the guest's", Strategy::Virtualize,
             Severity::Warning);
      break;
    case ZYDIS_MNEMONIC_RDTSCP:
      hazard(out, in, "rdtscp", "RDTSCP: host TSC time base and TSC_AUX (processor id) differ from the guest's",
             Strategy::Virtualize, Severity::Warning);
      break;
    case ZYDIS_MNEMONIC_RDPID:
      hazard(out, in, "rdpid", "RDPID returns the host processor id (TSC_AUX)", Strategy::Virtualize, Severity::Warning);
      break;
    case ZYDIS_MNEMONIC_XGETBV:
      hazard(out, in, "xgetbv", "XGETBV reports host XCR0; must stay consistent with virtualized CPUID",
             Strategy::Virtualize, Severity::Warning);
      break;
    case ZYDIS_MNEMONIC_XSETBV:
      hazard(out, in, "xsetbv", "XSETBV is privileged (#GP at CPL3)", Strategy::TrapAndEmulate, Severity::Error);
      break;
    case ZYDIS_MNEMONIC_RDPMC:
      hazard(out, in, "rdpmc", "RDPMC faults unless the OS enables user-mode counters; counter layout differs",
             Strategy::TrapAndEmulate, Severity::Warning);
      break;
    case ZYDIS_MNEMONIC_RDFSBASE:
    case ZYDIS_MNEMONIC_RDGSBASE:
    case ZYDIS_MNEMONIC_WRFSBASE:
    case ZYDIS_MNEMONIC_WRGSBASE:
      hazard(out, in, "fsgsbase", "FS/GS base access: #UD unless the OS enabled CR4.FSGSBASE; TLS base semantics differ",
             Strategy::TrapAndEmulate, Severity::Warning);
      break;
    // Approximate reciprocals (Intel SDM Vol. 2B / felixcloutier.com/x86/rcpps, /rcpss, /rsqrtps, /rsqrtss): the
    // architecture only bounds the relative error (|error| <= 1.5 * 2^-12); the lookup tables are
    // implementation-specific, so AMD and Intel return different bits for the same input. They run on the host,
    // but a guest that depends on its CPU's exact approximation (physics, hashing, replays) diverges.
    case ZYDIS_MNEMONIC_RCPPS:
    case ZYDIS_MNEMONIC_RCPSS:
    case ZYDIS_MNEMONIC_RSQRTPS:
    case ZYDIS_MNEMONIC_RSQRTSS:
    case ZYDIS_MNEMONIC_VRCPPS:
    case ZYDIS_MNEMONIC_VRCPSS:
    case ZYDIS_MNEMONIC_VRSQRTPS:
    case ZYDIS_MNEMONIC_VRSQRTSS:
      hazard(out, in, "vendor-approx-reciprocal",
             "approximate reciprocal / reciprocal square root: vendor-specific tables (relative error <= 1.5*2^-12) "
             "give results that differ between AMD and Intel",
             patch_strategy(in), Severity::Warning);
      break;
    default:
      if ((in.attributes & ZYDIS_ATTRIB_IS_PRIVILEGED) && in.mnemonic != ZYDIS_MNEMONIC_XSETBV)
        hazard(out, in, "privileged", "privileged instruction (#GP at CPL3 on the host)", Strategy::TrapAndEmulate,
               Severity::Error);
      break;
  }
  if (in.attributes & (ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS))
    hazard(out, in, "tls_segment",
           std::string((in.attributes & ZYDIS_ATTRIB_HAS_SEGMENT_FS) ? "fs" : "gs") +
               ": segment-relative access (guest TLS / thread-block layout differs from the host's)",
           Strategy::Virtualize, Severity::Warning);
  return out;
}

ScanReport scan_bytes(std::span<const uint8_t> code, uint64_t base, const HostFeatures& host) {
  ScanReport r;
  r.mode = "bytes";
  r.host = host;
  Decoder dec;
  size_t off = 0;
  while (off < code.size()) {
    Insn in;
    if (!dec.decode(code.subspan(off), base + off, in, true)) {
      ++r.undecodable_bytes;
      ++off;
      continue;
    }
    ++r.instructions_scanned;
    for (auto& f : classify(in, host)) r.findings.push_back(std::move(f));
    off += in.length;
  }
  return r;
}

ScanReport scan_image_linear(const Image& img, const HostFeatures& host) {
  ScanReport total;
  total.mode = "linear";
  total.host = host;
  for (const auto& s : img.sections) {
    if (!s.mapped || !(s.perms & kPermX) || s.file_size == 0) continue;
    auto bytes = img.file_bytes_at(s.vaddr);
    if (bytes.size() > s.file_size) bytes = bytes.first(static_cast<size_t>(s.file_size));
    ScanReport r = scan_bytes(bytes, s.vaddr, host);
    total.instructions_scanned += r.instructions_scanned;
    total.undecodable_bytes += r.undecodable_bytes;
    for (auto& f : r.findings) total.findings.push_back(std::move(f));
  }
  return total;
}

ScanReport scan_program(const Image& img, const Program& prog, const HostFeatures& host) {
  ScanReport r;
  r.mode = "cfg";
  r.host = host;
  Decoder dec;
  std::set<uint64_t> seen;  // instructions shared by several functions are reported once
  for (const auto& f : prog.functions) {
    for (const auto& b : f.blocks) {
      for (const auto& in : b.insns) {
        if (!seen.insert(in.address).second) continue;
        ++r.instructions_scanned;
        auto found = classify(in, host);
        if (found.empty()) continue;
        DecodedInsn d;
        const std::string text = dec.decode_at(img, in.address, d, true) ? d.insn.text : std::string{};
        for (auto& x : found) {
          x.text = text;
          x.function = f.entry;
          r.findings.push_back(std::move(x));
        }
      }
    }
  }
  std::sort(r.findings.begin(), r.findings.end(), [](const Finding& a, const Finding& b) { return a.address < b.address; });
  return r;
}

json::Value scan_to_json(const ScanReport& r) {
  using json::Value;
  Value j = Value::object();
  j["mode"] = r.mode;
  j["host_features"] = r.host.to_json();
  j["instructions_scanned"] = r.instructions_scanned;
  if (r.mode != "cfg") j["undecodable_bytes"] = r.undecodable_bytes;
  std::map<std::string, uint64_t> by_kind, by_strategy, by_feature, by_severity;
  for (const auto& f : r.findings) {
    ++by_kind[std::string(to_string(f.kind))];
    ++by_strategy[std::string(to_string(f.strategy))];
    ++by_feature[f.feature];
    ++by_severity[std::string(to_string(f.severity))];
  }
  auto hist = [](const std::map<std::string, uint64_t>& m) {
    Value o = Value::object();
    for (const auto& [k, v] : m) o[k] = v;
    return o;
  };
  Value summary = Value::object();
  summary["findings"] = static_cast<uint64_t>(r.findings.size());
  summary["by_kind"] = hist(by_kind);
  summary["by_strategy"] = hist(by_strategy);
  summary["by_feature"] = hist(by_feature);
  summary["by_severity"] = hist(by_severity);
  j["summary"] = std::move(summary);
  Value arr = Value::array();
  for (const auto& f : r.findings) {
    Value o = Value::object();
    o["address"] = hex_addr(f.address);
    o["bytes"] = bytes_hex(f.bytes);
    o["mnemonic"] = f.mnemonic;
    o["text"] = f.text;
    o["kind"] = std::string(to_string(f.kind));
    o["feature"] = f.feature;
    o["isa_set"] = f.isa_set;
    o["isa_ext"] = f.isa_ext;
    o["category"] = f.category;
    o["reason"] = f.reason;
    o["strategy"] = std::string(to_string(f.strategy));
    o["severity"] = std::string(to_string(f.severity));
    if (f.function) o["function"] = hex_addr(f.function);
    arr.push(std::move(o));
  }
  j["findings"] = std::move(arr);
  return j;
}

}  // namespace vi::recomp
