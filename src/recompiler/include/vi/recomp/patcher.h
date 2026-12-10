#pragma once
// Compatibility patcher: turns compat-scanner findings (vi/recomp/compat.h) into concrete code patches for a guest
// image that is executed natively on the host (Track B1, "ISA bridge").
//
//   ScanReport scan = scan_program(img, prog, host);
//   PatchPlan plan  = plan_patches(img, prog, scan, policy);         // pure analysis, no code generated
//   auto em = emit_patches(img, plan, policy, region_base, capacity); // trampolines + data area for region_base
//   // loader: copy em->region to region_base (code part RX, data page RW), apply em->image_writes, register
//   //         em->veh_sites with sse4a::VehBridge, fill the TSC parameters in the data area (PatchData).
//
// Methods (PatchMethod):
//   InlineRewrite  same-length in-place rewrite. MONITORX (0F 01 FA) -> 0F 1F 00 (NOP), MWAITX (0F 01 FB) ->
//                  F3 90 90 (PAUSE; NOP), MOVNTSD/MOVNTSS (F2/F3 0F 2B /r) -> MOVSD/MOVSS store (F2/F3 0F 11 /r).
//   Trampoline     the site's span (>= 5 bytes of whole instructions, see below) becomes `jmp rel32` + NOP fill;
//                  the trampoline holds the relocated span instructions with the hazardous one replaced, and
//                  ends with `jmp span_end`.
//   VehTrap        left in place; it raises #UD and sse4a::VehBridge emulates it (EXTRQ/INSERTQ only).
//   Refused        not patched; PatchSite::reason says why.
//
// Span rules: the span grows over whole instructions inside the site's basic block, forward first and then
// backward, until it is >= 5 bytes. It never contains a branch target other than its own start (any block start,
// jump-table target, function entry, call/tail-call target or image function hint), never a call, ret, indirect
// branch, syscall/int/hlt, never an instruction that writes RSP (the guest function's unwind codes describe those
// at their original offsets), never an instruction holding a load-time relocation (Image::relocations: the loader
// patches those bytes in place, so they can neither move nor be overwritten; a site holding one is Refused) and
// never another patch site. Relative branches and RIP-relative operands of moved
// instructions are re-encoded for their new address (ZydisEncoderDecodedInstructionToEncoderRequest +
// ZydisEncoderEncodeInstructionAbsolute, third_party/zydis/include/Zydis/Encoder.h); out of rel32 reach is an
// error. Register-form EXTRQ/INSERTQ always use VehTrap; any VehTrap is Refused for red-zone guests because the
// Windows exception dispatcher writes below RSP.
//
// Host rule: a replacement is only planned if the host the scan describes (ScanReport::host, e.g. a --host-features
// file) can execute it: BMI2 + SSE4.1 for EXTRQ/INSERTQ immediates (else VehTrap), BMI2 for RDTSC (+ RDTSCP for
// RDTSCP), AVX for the VEX RCP/RSQRT forms; otherwise Refused. An empty host feature set means this machine.
//
// Replacement invariants (checked by tests/unit/recompiler/test_patch_*.cpp):
// * STACK: a replacement that needs memory starts with `lea rsp,[rsp-(K-8f)]` [+ `pushfq` when it writes flags,
//   f = 1] and ends with [`popfq` +] `lea rsp,[rsp+(K-8f)]`. K = scratch (+8 for the flags slot) rounded up to 16,
//   plus 128 for red-zone guests. LEA does not touch flags; scratch is saved/restored with MOV; nothing is ever
//   written below RSP, and between the prolog and the epilog RSP is constant (guest RSP - K), so TrampolineInfo
//   fully describes the stack for unwind-info generation.
// * FLAGS: RFLAGS is unchanged; only CPUID and CLZERO use flag-writing instructions (inside the PUSHFQ/POPFQ
//   pair). EXTRQ/INSERTQ use PEXT/PDEP, RDTSC/RDTSCP use RORX/MULX/LEA/NOT — none of which writes RFLAGS.
// * MXCSR: equal to its pre-site value bit for bit (sticky flags included) after every replacement.
// * Every GPR/XMM/YMM the original instruction does not write is unchanged (upper YMM halves included).
// * CPUID stays serializing: the replacement executes the host CPUID once (outputs discarded) before answering
//   from the table (x64_emit.cpp emit_cpuid).
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "vi/core/json.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/compat.h"
#include "vi/recomp/image.h"
#include "vi/recomp/result.h"

namespace vi::recomp {

// RCP/RSQRT replacement policy. IeeeDeterministic: rcp(x) = fl(1/x), rsqrt(x) = fl(1/fl(sqrt(x))), evaluated
// under kTempMxcsr. Deterministic and vendor-independent, deliberately not bit-identical to either vendor's
// approximation (native relative error <= 1.5*2^-12). An AMD-table policy is deferred: no AMD hardware to
// generate the tables on.
enum class RcpPolicy : uint8_t { IeeeDeterministic };

// MXCSR used while a replacement divides: FTZ (bit 15) | all six exception masks (0x1F80) | DAZ (bit 6), RC =
// round-to-nearest. Why: RCPPS/RSQRTPS raise no SIMD floating-point exceptions, treat denormal sources as 0.0,
// flush tiny results to 0.0 and return a signed infinity for +-0.0 (felixcloutier.com/x86/rcpps, /rsqrtps,
// Intel SDM Vol. 2B), whereas DIVPS raises Overflow, Underflow, Invalid, Divide-by-Zero, Precision and Denormal
// (felixcloutier.com/x86/divps) and SQRTPS raises Invalid, Precision and Denormal (/sqrtps). Without the masks a
// guest running with ZM unmasked would fault on rcp(0), where the native instruction never does.
inline constexpr uint32_t kTempMxcsr = 0x9FC0;

struct CpuidLeaf {
  uint32_t leaf = 0;
  uint32_t subleaf = 0;
  bool match_subleaf = false;  // false: the entry answers every ECX (leaves that ignore the sub-leaf)
  uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
  bool operator==(const CpuidLeaf&) const = default;
};

struct PatchPolicy {
  RcpPolicy rcp = RcpPolicy::IeeeDeterministic;
  bool virtualize_cpuid = true;
  // Table the CPUID replacement answers from (an unknown leaf returns zeros). Empty: host_cpuid_profile(), with
  // CPUID 0x80000001:ECX[6] (SSE4a) set when the plan emulates EXTRQ/INSERTQ.
  std::vector<CpuidLeaf> cpuid_profile;
  bool rebase_tsc = true;
  // 0: the guest TSC runs at the host rate. Otherwise the loader, which knows the host TSC rate, writes
  // PatchData::tsc_mult = tsc_mult_for(guest_tsc_hz, host_hz). emit_patches always writes kTscMultIdentity.
  uint64_t guest_tsc_hz = 0;
  bool allow_veh_traps = true;
  bool guest_has_red_zone = false;  // SysV-style 128-byte red zone below RSP (Win64 has none)
};

// JSON form (CLI --policy): {"rcp": "ieee-deterministic", "virtualize_cpuid": true, "rebase_tsc": true,
//   "guest_tsc_hz": 0, "allow_veh_traps": true, "guest_has_red_zone": false,
//   "cpuid_profile": [{"leaf": 0, "subleaf": 0, "match_subleaf": false, "eax": 13, "ebx": ..., ...}]}
// Every key is optional; unknown keys are errors. Register values may also be "0x..." strings.
Result<PatchPolicy> policy_from_json_text(std::string_view text);
json::Value policy_to_json(const PatchPolicy& p);

// Host CPUID snapshot (vi::runtime::cpuid on the calling thread): basic leaves 0..max and extended leaves
// 0x80000000..max; sub-leaf leaves enumerated over ECX 0..63. All-zero entries are dropped (unknown -> zeros
// gives the same answer). Hybrid CPUs answer per core type (leaf 1AH, cache leaves, APIC ids): the snapshot is
// one consistent view, which is the point of virtualizing CPUID.
std::vector<CpuidLeaf> host_cpuid_profile();

enum class PatchMethod : uint8_t { InlineRewrite, Trampoline, VehTrap, Refused };
std::string_view to_string(PatchMethod m);  // "inline-rewrite" | "trampoline" | "veh-trap" | "refused"

// Replacement class of a site.
enum class PatchKind : uint8_t {
  None,      // no replacement for this finding (Refused)
  Rcp,       // RCPPS RCPSS VRCPPS VRCPSS
  Rsqrt,     // RSQRTPS RSQRTSS VRSQRTPS VRSQRTSS
  Extrq,     // EXTRQ (immediate form: trampoline; register form: VEH)
  Insertq,   // INSERTQ
  Movnt,     // MOVNTSD MOVNTSS
  MonitorX,  // MONITORX
  MwaitX,    // MWAITX
  Clzero,    // CLZERO
  Cpuid,     // CPUID
  Rdtsc,     // RDTSC
  Rdtscp,    // RDTSCP
};
std::string_view to_string(PatchKind k);

struct PatchSite {
  uint64_t address = 0;  // the hazardous instruction
  uint8_t length = 0;
  std::string mnemonic;
  std::string text;     // Intel syntax
  std::string finding;  // compat finding: missing feature or hazard class (several joined by ',')
  PatchKind kind = PatchKind::None;
  PatchMethod method = PatchMethod::Refused;
  uint64_t function = 0;  // containing function entry (0: not inside a recovered block)
  uint64_t block = 0;     // containing basic block start
  // Bytes rewritten in the image: [span_begin, span_end). Trampoline: jmp rel32 + NOP fill over the span.
  // InlineRewrite / VehTrap: the instruction itself.
  uint64_t span_begin = 0, span_end = 0;
  std::vector<uint64_t> moved;    // Trampoline: addresses of the span's instructions in order (site included)
  uint32_t trampoline_bytes = 0;  // Trampoline: exact size of this site's trampoline (alignment excluded)
  std::string reason;             // Refused: why. Otherwise a short note (empty when nothing to add)
};

struct PatchCounts {
  uint64_t sites = 0, inline_rewrite = 0, trampoline = 0, veh_trap = 0, refused = 0;
  std::map<std::string, uint64_t> by_kind;  // "<kind>/<method>" -> count
};

struct PatchPlan {
  std::vector<PatchSite> sites;  // one per finding address, sorted by address
  // Region layout emit_patches uses: trampolines (16-byte aligned) from offset 0, data area at
  // data_offset = align_up(trampoline_bytes_upper_bound, 4096) (own page, so the loader can keep it RW while the
  // code is RX), data_bytes long. region bytes needed = data_offset + data_bytes.
  uint64_t trampoline_bytes_upper_bound = 0;
  uint64_t data_bytes = 0;
  bool guest_has_red_zone = false;       // policy the trampolines were sized for (emit_patches must match)
  bool sse4a_emulated = false;           // EXTRQ/INSERTQ trampolined or trapped -> CPUID advertises SSE4a
  std::vector<CpuidLeaf> cpuid_profile;  // table written to the data area (empty unless a CPUID site is patched)
  uint64_t region_bytes() const;
  PatchCounts counts() const;
  json::Value to_json() const;
};

// Data area at region_base + data_offset. The loader writes the TSC parameters; everything else is written by
// emit_patches. RDTSC/RDTSCP replacements compute EDX:EAX = tsc_guest_base + ((tsc - tsc_host_base) * tsc_mult
// >> 32) (128-bit product, low 64 bits of the shifted result; tsc_mult = guest_hz/host_hz in 32.32 fixed point,
// 1 << 32 = same rate) and store the raw host TSC they read in tsc_last_raw (diagnostic/test slot; aligned 8-byte
// stores, so concurrent writers never tear it). RDTSCP sets ECX = tsc_aux.
struct alignas(64) PatchData {
  float ones[8];             // +0   1.0f x 8 (32-byte aligned: legacy MOVAPS / VEX VMOVAPS ymm)
  uint32_t temp_mxcsr;       // +32  kTempMxcsr
  uint32_t tsc_aux;          // +36
  uint64_t tsc_host_base;    // +40
  uint64_t tsc_guest_base;   // +48
  uint64_t tsc_mult;         // +56
  uint64_t tsc_last_raw;     // +64
  uint32_t cpuid_count;      // +72  entries that follow the header
  uint32_t reserved0;        // +76
  uint64_t reserved[6];      // +80
};
struct CpuidEntry {          // 32 bytes each, at PatchData + sizeof(PatchData)
  uint32_t leaf, subleaf, eax, ebx, ecx, edx, match_subleaf, reserved;
};
static_assert(sizeof(PatchData) == 128 && sizeof(CpuidEntry) == 32);
inline constexpr uint64_t kTscMultIdentity = uint64_t{1} << 32;
// 32.32 fixed-point ratio guest/host (0 when host_hz is 0 or the ratio does not fit 64 bits).
uint64_t tsc_mult_for(uint64_t guest_hz, uint64_t host_hz);
// Reference model of the RDTSC replacement (used by tests and the loader's self-check).
uint64_t guest_tsc_model(uint64_t raw_tsc, uint64_t host_base, uint64_t guest_base, uint64_t mult);

struct TrampolineInfo {
  uint64_t begin = 0, end = 0;   // trampoline code [begin, end) in the region
  uint64_t site = 0;             // guest VA of the replaced instruction
  uint64_t span_begin = 0, span_end = 0;
  uint64_t guest_function = 0;   // containing guest function entry (its unwind codes apply inside the trampoline)
  uint32_t stack_bytes = 0;      // K: bytes held below the guest RSP between prolog and epilog (0: no stack use)
  uint32_t prolog_size = 0;      // offset from begin of the first byte after the stack prolog (0 if K == 0)
  // [replacement_begin, replacement_end): the replacement of the site; before it the relocated span instructions
  // that preceded the site, after it those that followed, then `jmp span_end` (offsets from begin).
  uint32_t replacement_begin = 0, replacement_end = 0;
  // Layout for unwind-info generation (offsets from begin; all 0 when stack_bytes == 0):
  uint32_t alloc_begin = 0;      // `lea rsp,[rsp-(K-8*saves_flags)]`
  uint32_t alloc_end = 0;        // after it: RSP = guest RSP - (K - 8*saves_flags)
  bool saves_flags = false;      // `pushfq` spans [alloc_end, prolog_size): RSP = guest RSP - K after it
  uint32_t epilog_begin = 0;     // first epilog instruction (`popfq` or the LEA); RSP = guest RSP - K before it
  uint32_t epilog_end = 0;       // after the epilog: RSP = guest RSP again
};

struct ImageWrite {
  uint64_t address = 0;
  std::vector<uint8_t> bytes;
};

struct VehSite {
  uint64_t address = 0;
  uint32_t length = 0;
};

struct EmittedPatches {
  std::vector<ImageWrite> image_writes;  // guest bytes to overwrite (sorted, non-overlapping)
  std::vector<uint8_t> region;           // copy to region_base: trampolines, then the data area
  uint64_t region_base = 0;
  std::vector<TrampolineInfo> trampolines;
  std::vector<VehSite> veh_sites;        // register with sse4a::VehBridge
  uint64_t data_offset = 0;              // PatchData lives at region_base + data_offset (page aligned)
  uint64_t code_bytes = 0;               // bytes of trampoline code actually emitted (<= data_offset)
};

PatchPlan plan_patches(const Image& img, const Program& prog, const ScanReport& scan, const PatchPolicy& policy);

// region_base: where the region will be mapped (within rel32 reach of every span). capacity: bytes available
// there. Errors: capacity too small, a target out of rel32 reach, an instruction the encoder cannot re-encode.
Result<EmittedPatches> emit_patches(const Image& img, const PatchPlan& plan, const PatchPolicy& policy,
                                    uint64_t region_base, uint64_t capacity);

bool rel32_reachable(uint64_t next_insn, uint64_t target);

json::Value emitted_to_json(const EmittedPatches& e);

}  // namespace vi::recomp
