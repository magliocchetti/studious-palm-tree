// Compatibility patcher: planning (span rules), emission (trampolines + data area) and JSON reports.
// See include/vi/recomp/patcher.h for the contract and x64_emit.cpp for the replacement sequences.
#include "vi/recomp/patcher.h"

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <set>

#include "vi/core/json_read.h"
#include "x64_emit.h"

#if VI_RECOMP_HAS_RUNTIME
#include "vi/runtime/cpuid.h"
#endif

namespace vi::recomp {

using detail::Asm;
using detail::DataRefs;
using detail::StackLayout;

namespace {

constexpr uint64_t kMinSpan = 5;  // jmp rel32
constexpr uint64_t kPage = 4096;
constexpr uint64_t kTrampolineAlign = 16;

uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

}  // namespace

// ------------------------------------------------------------------------------------------------------------
// Names, TSC helpers
// ------------------------------------------------------------------------------------------------------------

std::string_view to_string(PatchMethod m) {
  switch (m) {
    case PatchMethod::InlineRewrite: return "inline-rewrite";
    case PatchMethod::Trampoline: return "trampoline";
    case PatchMethod::VehTrap: return "veh-trap";
    case PatchMethod::Refused: return "refused";
  }
  return "?";
}

std::string_view to_string(PatchKind k) {
  switch (k) {
    case PatchKind::None: return "none";
    case PatchKind::Rcp: return "rcp";
    case PatchKind::Rsqrt: return "rsqrt";
    case PatchKind::Extrq: return "extrq";
    case PatchKind::Insertq: return "insertq";
    case PatchKind::Movnt: return "movnt";
    case PatchKind::MonitorX: return "monitorx";
    case PatchKind::MwaitX: return "mwaitx";
    case PatchKind::Clzero: return "clzero";
    case PatchKind::Cpuid: return "cpuid";
    case PatchKind::Rdtsc: return "rdtsc";
    case PatchKind::Rdtscp: return "rdtscp";
  }
  return "?";
}

uint64_t tsc_mult_for(uint64_t guest_hz, uint64_t host_hz) {
  if (host_hz == 0) return 0;
  const uint64_t hi = guest_hz >> 32, lo = guest_hz << 32;
  if (hi >= host_hz) return 0;  // (guest << 32) / host would not fit 64 bits
  uint64_t rem = 0;
  return _udiv128(hi, lo, host_hz, &rem);
}

uint64_t guest_tsc_model(uint64_t raw_tsc, uint64_t host_base, uint64_t guest_base, uint64_t mult) {
  uint64_t hi = 0;
  const uint64_t lo = _umul128(raw_tsc - host_base, mult, &hi);
  return guest_base + ((hi << 32) | (lo >> 32));
}

bool rel32_reachable(uint64_t next_insn, uint64_t target) {
  const int64_t d = static_cast<int64_t>(target - next_insn);
  return d >= std::numeric_limits<int32_t>::min() && d <= std::numeric_limits<int32_t>::max();
}

// ------------------------------------------------------------------------------------------------------------
// CPUID profile
// ------------------------------------------------------------------------------------------------------------
namespace {

CpuidLeaf query_cpuid(uint32_t leaf, uint32_t sub) {
  CpuidLeaf e;
  e.leaf = leaf;
  e.subleaf = sub;
#if VI_RECOMP_HAS_RUNTIME
  const runtime::CpuidRegs r = runtime::cpuid(leaf, sub);
  e.eax = r.eax;
  e.ebx = r.ebx;
  e.ecx = r.ecx;
  e.edx = r.edx;
#else
  int r[4] = {};
  __cpuidex(r, static_cast<int>(leaf), static_cast<int>(sub));
  e.eax = static_cast<uint32_t>(r[0]);
  e.ebx = static_cast<uint32_t>(r[1]);
  e.ecx = static_cast<uint32_t>(r[2]);
  e.edx = static_cast<uint32_t>(r[3]);
#endif
  return e;
}

bool same_regs(const CpuidLeaf& a, const CpuidLeaf& b) {
  return a.eax == b.eax && a.ebx == b.ebx && a.ecx == b.ecx && a.edx == b.edx;
}
bool all_zero(const CpuidLeaf& a) { return (a.eax | a.ebx | a.ecx | a.edx) == 0; }

// A leaf is treated as sub-leaf indexed when ECX = 1..3 changes the answer (measured, not from a table: leaves
// that ignore ECX answer identically). Sub-leaf leaves are enumerated over ECX = 0..63.
void snapshot_range(std::vector<CpuidLeaf>& out, uint32_t first, uint32_t last) {
  for (uint32_t leaf = first;; ++leaf) {
    const CpuidLeaf s0 = query_cpuid(leaf, 0);
    bool indexed = false;
    for (uint32_t k = 1; k < 4 && !indexed; ++k) indexed = !same_regs(query_cpuid(leaf, k), s0);
    if (!indexed) {
      if (!all_zero(s0)) out.push_back(s0);
    } else {
      for (uint32_t k = 0; k < 64; ++k) {
        CpuidLeaf e = query_cpuid(leaf, k);
        e.match_subleaf = true;
        if (!all_zero(e)) out.push_back(e);
      }
    }
    if (leaf == last) break;
  }
}

}  // namespace

std::vector<CpuidLeaf> host_cpuid_profile() {
  // Pin the calling thread to the processor it runs on for the snapshot: on this hybrid CPU leaf 1 EBX, leaf 0BH/1FH
  // EDX (APIC ids), leaf 1AH and the cache leaves differ between P- and LP-E cores, and a migration in the middle
  // would mix two views (and fool the sub-leaf detection). The previous affinity is restored afterwards.
  PROCESSOR_NUMBER pn{};
  GetCurrentProcessorNumberEx(&pn);
  GROUP_AFFINITY pin{}, old{};
  pin.Group = pn.Group;
  pin.Mask = KAFFINITY{1} << pn.Number;
  const bool pinned = SetThreadGroupAffinity(GetCurrentThread(), &pin, &old) != 0;
  std::vector<CpuidLeaf> out;
  const uint32_t max_basic = std::min<uint32_t>(query_cpuid(0, 0).eax, 0xFF);
  snapshot_range(out, 0, max_basic);
  const uint32_t max_ext = query_cpuid(0x80000000u, 0).eax;
  if (max_ext >= 0x80000000u) snapshot_range(out, 0x80000000u, std::min<uint32_t>(max_ext, 0x800000FFu));
  if (pinned) SetThreadGroupAffinity(GetCurrentThread(), &old, nullptr);
  return out;
}

// ------------------------------------------------------------------------------------------------------------
// Policy JSON
// ------------------------------------------------------------------------------------------------------------
namespace {

std::optional<uint64_t> json_u64(const json::Value& v) {
  if (auto u = v.as_uint64()) return u;
  if (const std::string* s = v.as_string()) return parse_u64(*s);
  return std::nullopt;
}

std::optional<uint32_t> json_u32(const json::Value& v) {
  auto u = json_u64(v);
  if (!u || *u > 0xFFFFFFFFull) return std::nullopt;
  return static_cast<uint32_t>(*u);
}

}  // namespace

Result<PatchPolicy> policy_from_json_text(std::string_view text) {
  json::ParseOptions opt;
  opt.allow_bom = true;
  auto doc = json::parse(text, opt);
  if (!doc) return make_error("policy JSON: " + doc.error().message, doc.error().offset);
  const json::Object* obj = doc->as_object();
  if (!obj) return make_error("policy JSON must be an object");
  PatchPolicy p;
  auto boolean = [](const json::Value& v, const std::string& k, bool& dst) -> Result<void> {
    auto b = v.as_bool();
    if (!b) return make_error("policy key '" + k + "' must be true/false");
    dst = *b;
    return {};
  };
  for (const auto& [k, v] : *obj) {
    Result<void> r;
    if (k == "rcp") {
      const std::string* s = v.as_string();
      if (!s || *s != "ieee-deterministic") return make_error("policy 'rcp' must be \"ieee-deterministic\"");
      p.rcp = RcpPolicy::IeeeDeterministic;
    } else if (k == "virtualize_cpuid") {
      r = boolean(v, k, p.virtualize_cpuid);
    } else if (k == "rebase_tsc") {
      r = boolean(v, k, p.rebase_tsc);
    } else if (k == "allow_veh_traps") {
      r = boolean(v, k, p.allow_veh_traps);
    } else if (k == "guest_has_red_zone") {
      r = boolean(v, k, p.guest_has_red_zone);
    } else if (k == "guest_tsc_hz") {
      auto u = json_u64(v);
      if (!u) return make_error("policy 'guest_tsc_hz' must be an unsigned integer");
      p.guest_tsc_hz = *u;
    } else if (k == "cpuid_profile") {
      const json::Array* arr = v.as_array();
      if (!arr) return make_error("policy 'cpuid_profile' must be an array");
      for (const auto& e : *arr) {
        const json::Object* eo = e.as_object();
        if (!eo) return make_error("cpuid_profile entries must be objects");
        CpuidLeaf c;
        for (const auto& [ek, ev] : *eo) {
          if (ek == "match_subleaf") {
            auto b = ev.as_bool();
            if (!b) return make_error("cpuid_profile 'match_subleaf' must be true/false");
            c.match_subleaf = *b;
            continue;
          }
          uint32_t* dst = ek == "leaf"      ? &c.leaf
                          : ek == "subleaf" ? &c.subleaf
                          : ek == "eax"     ? &c.eax
                          : ek == "ebx"     ? &c.ebx
                          : ek == "ecx"     ? &c.ecx
                          : ek == "edx"     ? &c.edx
                                            : nullptr;
          if (!dst) return make_error("unknown cpuid_profile key '" + ek + "'");
          auto u = json_u32(ev);
          if (!u) return make_error("cpuid_profile '" + ek + "' must be a 32-bit unsigned integer or \"0x..\"");
          *dst = *u;
        }
        p.cpuid_profile.push_back(c);
      }
    } else {
      return make_error("unknown policy key '" + k + "'");
    }
    if (!r) return std::unexpected(r.error());
  }
  return p;
}

json::Value policy_to_json(const PatchPolicy& p) {
  json::Value j = json::Value::object();
  j["rcp"] = "ieee-deterministic";
  j["virtualize_cpuid"] = p.virtualize_cpuid;
  j["rebase_tsc"] = p.rebase_tsc;
  j["guest_tsc_hz"] = p.guest_tsc_hz;
  j["allow_veh_traps"] = p.allow_veh_traps;
  j["guest_has_red_zone"] = p.guest_has_red_zone;
  j["cpuid_profile_entries"] = static_cast<uint64_t>(p.cpuid_profile.size());
  return j;
}

// ------------------------------------------------------------------------------------------------------------
// Planning
// ------------------------------------------------------------------------------------------------------------
namespace {

PatchKind kind_for(ZydisMnemonic m) {
  switch (m) {
    case ZYDIS_MNEMONIC_RCPPS:
    case ZYDIS_MNEMONIC_RCPSS:
    case ZYDIS_MNEMONIC_VRCPPS:
    case ZYDIS_MNEMONIC_VRCPSS: return PatchKind::Rcp;
    case ZYDIS_MNEMONIC_RSQRTPS:
    case ZYDIS_MNEMONIC_RSQRTSS:
    case ZYDIS_MNEMONIC_VRSQRTPS:
    case ZYDIS_MNEMONIC_VRSQRTSS: return PatchKind::Rsqrt;
    case ZYDIS_MNEMONIC_EXTRQ: return PatchKind::Extrq;
    case ZYDIS_MNEMONIC_INSERTQ: return PatchKind::Insertq;
    case ZYDIS_MNEMONIC_MOVNTSD:
    case ZYDIS_MNEMONIC_MOVNTSS: return PatchKind::Movnt;
    case ZYDIS_MNEMONIC_MONITORX: return PatchKind::MonitorX;
    case ZYDIS_MNEMONIC_MWAITX: return PatchKind::MwaitX;
    case ZYDIS_MNEMONIC_CLZERO: return PatchKind::Clzero;
    case ZYDIS_MNEMONIC_CPUID: return PatchKind::Cpuid;
    case ZYDIS_MNEMONIC_RDTSC: return PatchKind::Rdtsc;
    case ZYDIS_MNEMONIC_RDTSCP: return PatchKind::Rdtscp;
    default: return PatchKind::None;
  }
}

// The compat finding that justifies each replacement (a CPUID on a host that is simply missing nothing still has
// the "cpuid" hazard; an RCPPS has "vendor-approx-reciprocal"; EXTRQ needs a missing "sse4a").
const char* required_finding(PatchKind k) {
  switch (k) {
    case PatchKind::Rcp:
    case PatchKind::Rsqrt: return "vendor-approx-reciprocal";
    case PatchKind::Extrq:
    case PatchKind::Insertq:
    case PatchKind::Movnt: return "sse4a";
    case PatchKind::MonitorX:
    case PatchKind::MwaitX: return "monitorx";
    case PatchKind::Clzero: return "clzero";
    case PatchKind::Cpuid: return "cpuid";
    case PatchKind::Rdtsc: return "rdtsc";
    case PatchKind::Rdtscp: return "rdtscp";
    default: return "";
  }
}

bool is_sse4a(PatchKind k) { return k == PatchKind::Extrq || k == PatchKind::Insertq; }

// Host features the replacement code itself executes (x64_emit.cpp): PEXT/PDEP (BMI2) and PINSRQ (SSE4.1) for the
// EXTRQ/INSERTQ immediate forms, RORX/MULX (BMI2) for RDTSC/RDTSCP (plus RDTSCP itself), VEX arithmetic (AVX) for
// the VEX RCP/RSQRT forms. Everything else is x86-64 baseline (SSE2). The planner checks them against the host the
// scan was made for (ScanReport::host, e.g. a --host-features file), so a plan never contains a trampoline that
// would #UD on that host. Returns the first missing feature, or nullptr. A report without host information (empty
// feature set) describes this machine, which has all of them (config/hardware_profile.json: BMI2, AVX2).
const char* missing_host_feature(PatchKind k, const DecodedInsn& d, const HostFeatures& host) {
  if (host.names().empty()) return nullptr;
  auto need = [&](const char* f) -> const char* { return host.has(f) ? nullptr : f; };
  switch (k) {
    case PatchKind::Extrq:
    case PatchKind::Insertq:
      if (const char* m = need("bmi2")) return m;
      return need("sse4_1");
    case PatchKind::Rdtsc: return need("bmi2");
    case PatchKind::Rdtscp:
      if (const char* m = need("bmi2")) return m;
      return need("rdtscp");
    case PatchKind::Rcp:
    case PatchKind::Rsqrt: return d.zi.encoding == ZYDIS_INSTRUCTION_ENCODING_VEX ? need("avx") : nullptr;
    default: return nullptr;
  }
}

struct SiteLoc {
  const Function* fn = nullptr;
  const BasicBlock* block = nullptr;
  size_t index = 0;
};

struct Built {
  std::vector<uint8_t> code;
  StackLayout layout;
  uint32_t replacement_begin = 0, replacement_end = 0;
};

Result<Built> build_trampoline(const Image& img, const PatchSite& s, const DataRefs& d, bool red_zone, uint64_t at) {
  Decoder dec;
  Asm a(at);
  Built b;
  for (uint64_t addr : s.moved) {
    DecodedInsn di;
    if (!dec.decode_at(img, addr, di)) return make_error("undecodable instruction in the span", addr);
    if (addr == s.address) {
      b.replacement_begin = a.offset();
      auto l = detail::emit_replacement(a, s.kind, di, addr, d, red_zone);
      if (!l) return std::unexpected(l.error());
      b.layout = *l;
      b.replacement_end = a.offset();
    } else {
      auto r = detail::emit_relocated(a, di, addr);
      if (!r) return std::unexpected(r.error());
    }
  }
  a.jmp_abs(s.span_end);
  if (!a.finish()) return make_error(a.error(), s.address);
  b.code = a.code();
  return b;
}

}  // namespace

uint64_t PatchPlan::region_bytes() const { return align_up(trampoline_bytes_upper_bound, kPage) + data_bytes; }

PatchCounts PatchPlan::counts() const {
  PatchCounts c;
  for (const auto& s : sites) {
    ++c.sites;
    switch (s.method) {
      case PatchMethod::InlineRewrite: ++c.inline_rewrite; break;
      case PatchMethod::Trampoline: ++c.trampoline; break;
      case PatchMethod::VehTrap: ++c.veh_trap; break;
      case PatchMethod::Refused: ++c.refused; break;
    }
    ++c.by_kind[std::string(to_string(s.kind)) + "/" + std::string(to_string(s.method))];
  }
  return c;
}

PatchPlan plan_patches(const Image& img, const Program& prog, const ScanReport& scan, const PatchPolicy& policy) {
  PatchPlan plan;
  plan.guest_has_red_zone = policy.guest_has_red_zone;
  Decoder dec;

  // ---- program index: instruction locations and every address control can enter at ----
  // branch_targets: addresses some transfer lands on (jump/jcc/jump-table edges, calls, tail calls, entries, hints).
  // entries (never strictly inside a span) = branch_targets + every basic-block start.
  std::map<uint64_t, SiteLoc> where;
  std::set<uint64_t> branch_targets, entries;
  for (const auto& f : prog.functions) {
    branch_targets.insert(f.entry);
    for (const auto& b : f.blocks) {
      entries.insert(b.start);
      for (size_t i = 0; i < b.insns.size(); ++i) where.emplace(b.insns[i].address, SiteLoc{&f, &b, i});
    }
    for (const auto& e : f.edges)
      if (e.kind == EdgeKind::Jump || e.kind == EdgeKind::CondTaken || e.kind == EdgeKind::JumpTable)
        branch_targets.insert(e.to);
    for (const auto& jt : f.jump_tables) branch_targets.insert(jt.targets.begin(), jt.targets.end());
    for (const auto& c : f.calls)
      if (c.direct) branch_targets.insert(c.target);
    for (const auto& t : f.tail_calls) branch_targets.insert(t.second);
  }
  for (const auto& h : img.function_hints) branch_targets.insert(h.addr);
  for (const auto& e : img.exports) branch_targets.insert(e.addr);
  entries.insert(branch_targets.begin(), branch_targets.end());
  auto boundary = [&](uint64_t a) {
    return std::string(branch_targets.count(a) ? "branch target at " : "basic-block boundary at ") + hex_addr(a);
  };

  // Load-time relocations (PE base relocations, ELF dynamic relocations). The patcher works on the file bytes at
  // the preferred base, but the loader rewrites relocated bytes in place: an instruction holding one (e.g.
  // `mov r64, imm64` with a DIR64 relocation) would keep the unrebased value once copied into a trampoline, and a
  // fix-up landing in a span would corrupt the `jmp rel32` written there. Such instructions are never rewritten
  // or moved. Same conservative window as the lifter (lifter_c.cpp has_relocation): a relocation patches at most
  // 8 bytes from its address, so candidates start in [a-7, a+len). Type 0 (PE ABSOLUTE padding / R_X86_64_NONE)
  // patches nothing.
  std::vector<uint64_t> relocs;
  relocs.reserve(img.relocations.size());
  for (const auto& r : img.relocations)
    if (r.type != 0) relocs.push_back(r.addr);
  std::sort(relocs.begin(), relocs.end());
  auto has_reloc = [&](uint64_t a, uint64_t len) {
    auto it = std::lower_bound(relocs.begin(), relocs.end(), a >= 7 ? a - 7 : 0);
    return it != relocs.end() && *it < a + len;
  };

  // ---- pass 1: one site per finding address, classified ----
  std::map<uint64_t, std::vector<const Finding*>> by_addr;
  for (const auto& f : scan.findings) by_addr[f.address].push_back(&f);
  for (const auto& [addr, fs] : by_addr) {
    PatchSite s;
    s.address = addr;
    bool has_required = false;
    DecodedInsn d;
    const bool decoded = dec.decode_at(img, addr, d, true);
    const PatchKind k = decoded ? kind_for(d.zi.mnemonic) : PatchKind::None;
    for (const Finding* f : fs) {
      if (!s.finding.empty()) s.finding += ",";
      s.finding += f->feature;
      if (f->feature == required_finding(k)) has_required = true;
    }
    if (!decoded) {
      s.reason = "undecodable at the finding address";
      s.mnemonic = fs.front()->mnemonic;
      plan.sites.push_back(std::move(s));
      continue;
    }
    s.length = d.insn.length;
    s.mnemonic = std::string(d.insn.mnemonic_text());
    s.text = d.insn.text;
    s.kind = has_required ? k : PatchKind::None;
    if (s.kind == PatchKind::Cpuid && !policy.virtualize_cpuid) {
      s.kind = PatchKind::None;
      s.reason = "CPUID virtualization disabled by policy";
    } else if ((s.kind == PatchKind::Rdtsc || s.kind == PatchKind::Rdtscp) && !policy.rebase_tsc) {
      s.kind = PatchKind::None;
      s.reason = "TSC rebasing disabled by policy";
    } else if (s.kind == PatchKind::None) {
      s.reason = "no Phase 1 replacement for '" + s.finding + "'";
    }
    plan.sites.push_back(std::move(s));
  }
  std::set<uint64_t> actionable;
  for (const auto& s : plan.sites)
    if (s.kind != PatchKind::None) actionable.insert(s.address);

  // ---- pass 2: methods and spans ----
  std::vector<std::pair<uint64_t, uint64_t>> claimed;
  auto overlaps = [&](uint64_t b, uint64_t e) {
    return std::any_of(claimed.begin(), claimed.end(), [&](const auto& c) { return b < c.second && c.first < e; });
  };
  auto refuse = [](PatchSite& s, std::string why) {
    s.method = PatchMethod::Refused;
    s.reason = std::move(why);
  };
  auto veh = [&](PatchSite& s, const std::string& context) {
    if (!policy.allow_veh_traps) return refuse(s, context + "VEH traps are disabled by policy");
    if (policy.guest_has_red_zone)
      return refuse(s, context + "VEH trap refused for a red-zone guest: the Windows exception dispatcher writes "
                                 "the exception context below RSP, into the guest's red zone");
    s.method = PatchMethod::VehTrap;
    s.span_begin = s.address;
    s.span_end = s.address + s.length;
    s.reason = context.empty() ? "register form: emulated by sse4a::VehBridge" : context + "emulated by sse4a::VehBridge";
    claimed.emplace_back(s.span_begin, s.span_end);
  };

  for (auto& s : plan.sites) {
    if (s.kind == PatchKind::None) {
      s.method = PatchMethod::Refused;
      continue;
    }
    auto loc_it = where.find(s.address);
    if (loc_it == where.end()) {
      refuse(s, "not inside a recovered basic block");
      continue;
    }
    const SiteLoc& loc = loc_it->second;
    s.function = loc.fn->entry;
    s.block = loc.block->start;
    DecodedInsn d;
    if (!dec.decode_at(img, s.address, d)) {
      refuse(s, "undecodable");
      continue;
    }
    const bool sse4a_reg = is_sse4a(s.kind) && !(d.zi.raw.imm[0].size == 8 && d.zi.raw.imm[1].size == 8);
    // VEH sites are not rewritten (the handler decodes the live, relocated bytes); every other method is. An
    // EXTRQ/INSERTQ immediate form flagged here (only the conservative window can flag one: it has no displacement)
    // therefore falls back to the VEH like any other immediate form without a span.
    if (!sse4a_reg && has_reloc(s.address, s.length)) {
      const std::string why = "the instruction contains a load-time relocation (the loader patches its bytes in place)";
      if (is_sse4a(s.kind)) veh(s, why + "; ");
      else refuse(s, why);
      continue;
    }
    // The replacement must itself run on the scan's host (the VEH emulation of EXTRQ/INSERTQ is plain C++).
    if (!sse4a_reg) {
      if (const char* need = missing_host_feature(s.kind, d, scan.host)) {
        const std::string why = std::string("the replacement uses ") + need + ", which the scan's host lacks";
        if (is_sse4a(s.kind)) veh(s, why + "; ");
        else refuse(s, why);
        continue;
      }
    }

    if (s.kind == PatchKind::Movnt || s.kind == PatchKind::MonitorX || s.kind == PatchKind::MwaitX) {
      auto bytes = detail::inline_rewrite_bytes(s.kind, d);
      if (!bytes) {
        refuse(s, bytes.error().message);
        continue;
      }
      s.method = PatchMethod::InlineRewrite;
      s.span_begin = s.address;
      s.span_end = s.address + s.length;
      claimed.emplace_back(s.span_begin, s.span_end);
      continue;
    }
    const bool sse4a_imm = is_sse4a(s.kind) && !sse4a_reg;
    if (sse4a_reg) {
      veh(s, "");
      continue;
    }

    // ---- span growth inside the block: forward, then backward ----
    const BasicBlock& b = *loc.block;
    size_t lo = loc.index, hi = loc.index + 1;
    uint64_t bytes = s.length;
    std::string stop_fwd, stop_bwd;
    auto movable = [&](const Insn& in, std::string& why) {
      if (actionable.count(in.address)) {
        why = "neighbour " + hex_addr(in.address) + " is itself a patch site";
        return false;
      }
      if (overlaps(in.address, in.next())) {
        why = "neighbour " + hex_addr(in.address) + " belongs to another patch span";
        return false;
      }
      if (has_reloc(in.address, in.length)) {
        why = "neighbour " + hex_addr(in.address) + " contains a load-time relocation";
        return false;
      }
      DecodedInsn nd;
      if (!dec.decode_at(img, in.address, nd)) {
        why = "neighbour " + hex_addr(in.address) + " is undecodable";
        return false;
      }
      std::string w;
      if (!detail::relocatable(nd, in.address, &w)) {
        why = "neighbour " + hex_addr(in.address) + ": " + w;
        return false;
      }
      return true;
    };
    while (bytes < kMinSpan && hi < b.insns.size()) {
      const Insn& n = b.insns[hi];
      if (entries.count(n.address)) {
        stop_fwd = boundary(n.address);
        break;
      }
      if (!movable(n, stop_fwd)) break;
      bytes += n.length;
      ++hi;
    }
    if (bytes < kMinSpan && stop_fwd.empty())
      stop_fwd = entries.count(b.end) ? boundary(b.end) : std::string("end of the basic block");
    while (bytes < kMinSpan && lo > 0) {
      // The current start becomes interior once the previous instruction joins: it must not be a branch target.
      if (entries.count(b.insns[lo].address)) {
        stop_bwd = boundary(b.insns[lo].address);
        break;
      }
      const Insn& p = b.insns[lo - 1];
      if (!movable(p, stop_bwd)) break;
      bytes += p.length;
      --lo;
    }
    if (bytes < kMinSpan && stop_bwd.empty()) stop_bwd = boundary(b.start);

    if (bytes < kMinSpan) {
      const std::string why = "no " + std::to_string(kMinSpan) + "-byte span (forward: " + stop_fwd +
                              "; backward: " + stop_bwd + ")";
      if (sse4a_imm) veh(s, why + "; ");
      else refuse(s, why);
      continue;
    }
    s.span_begin = b.insns[lo].address;
    s.span_end = b.insns[hi - 1].next();
    s.moved.clear();
    for (size_t k = lo; k < hi; ++k) s.moved.push_back(b.insns[k].address);
    // Trial emission at the site's own address (data refs there too): the exact final size, because every branch
    // is rel32 and every data reference RIP+disp32, so the length does not depend on where the code lands.
    auto t = build_trampoline(img, s, DataRefs::at(s.address), policy.guest_has_red_zone, s.address);
    if (!t) {
      const std::string why = "replacement cannot be emitted: " + t.error().message;
      s.moved.clear();
      s.span_begin = s.span_end = 0;
      if (sse4a_imm) veh(s, why + "; ");
      else refuse(s, why);
      continue;
    }
    s.method = PatchMethod::Trampoline;
    s.trampoline_bytes = static_cast<uint32_t>(t->code.size());
    claimed.emplace_back(s.span_begin, s.span_end);
  }

  // ---- region layout ----
  bool cpuid_patched = false;
  for (const auto& s : plan.sites) {
    if (s.method == PatchMethod::Trampoline) plan.trampoline_bytes_upper_bound += align_up(s.trampoline_bytes, kTrampolineAlign);
    if (is_sse4a(s.kind) && (s.method == PatchMethod::Trampoline || s.method == PatchMethod::VehTrap))
      plan.sse4a_emulated = true;
    if (s.kind == PatchKind::Cpuid && s.method == PatchMethod::Trampoline) cpuid_patched = true;
  }
  if (cpuid_patched) {
    if (!policy.cpuid_profile.empty()) {
      plan.cpuid_profile = policy.cpuid_profile;
    } else {
      plan.cpuid_profile = host_cpuid_profile();
      if (plan.sse4a_emulated) {
        // CPUID Fn8000_0001_ECX[6] = SSE4A (AMD APM Vol. 3, Appendix E): advertise what the patches emulate.
        auto it = std::find_if(plan.cpuid_profile.begin(), plan.cpuid_profile.end(),
                               [](const CpuidLeaf& e) { return e.leaf == 0x80000001u; });
        if (it != plan.cpuid_profile.end()) it->ecx |= 1u << 6;
        else plan.cpuid_profile.push_back({0x80000001u, 0, false, 0, 0, 1u << 6, 0});
      }
    }
  }
  plan.data_bytes = sizeof(PatchData) + plan.cpuid_profile.size() * sizeof(CpuidEntry);
  return plan;
}

// ------------------------------------------------------------------------------------------------------------
// Emission
// ------------------------------------------------------------------------------------------------------------

Result<EmittedPatches> emit_patches(const Image& img, const PatchPlan& plan, const PatchPolicy& policy,
                                    uint64_t region_base, uint64_t capacity) {
  if (plan.guest_has_red_zone != policy.guest_has_red_zone)
    return make_error("emit_patches: policy.guest_has_red_zone differs from the one the plan was made with");
  if (region_base % kPage != 0) return make_error("emit_patches: region_base must be page aligned", region_base);
  EmittedPatches e;
  e.region_base = region_base;
  e.data_offset = align_up(plan.trampoline_bytes_upper_bound, kPage);
  const uint64_t total = e.data_offset + plan.data_bytes;
  if (total > capacity)
    return make_error("emit_patches: region needs " + std::to_string(total) + " bytes, capacity is " +
                          std::to_string(capacity),
                      region_base);
  e.region.assign(static_cast<size_t>(total), 0);
  std::fill(e.region.begin(), e.region.begin() + static_cast<ptrdiff_t>(e.data_offset), uint8_t{0xCC});
  const DataRefs refs = DataRefs::at(region_base + e.data_offset);
  Decoder dec;
  uint64_t off = 0;
  for (const auto& s : plan.sites) {
    switch (s.method) {
      case PatchMethod::Refused: break;
      case PatchMethod::VehTrap: e.veh_sites.push_back({s.address, s.length}); break;
      case PatchMethod::InlineRewrite: {
        DecodedInsn d;
        if (!dec.decode_at(img, s.address, d)) return make_error("undecodable inline-rewrite site", s.address);
        auto bytes = detail::inline_rewrite_bytes(s.kind, d);
        if (!bytes) return std::unexpected(bytes.error());
        e.image_writes.push_back({s.address, std::move(*bytes)});
        break;
      }
      case PatchMethod::Trampoline: {
        off = align_up(off, kTrampolineAlign);
        const uint64_t at = region_base + off;
        auto t = build_trampoline(img, s, refs, policy.guest_has_red_zone, at);
        if (!t) return std::unexpected(t.error());
        if (t->code.size() != s.trampoline_bytes)
          return make_error("trampoline size differs from the plan (" + std::to_string(t->code.size()) + " vs " +
                                std::to_string(s.trampoline_bytes) + ")",
                            s.address);
        if (off + t->code.size() > e.data_offset) return make_error("trampolines overflow the planned area", s.address);
        std::copy(t->code.begin(), t->code.end(), e.region.begin() + static_cast<ptrdiff_t>(off));
        TrampolineInfo ti;
        ti.begin = at;
        ti.end = at + t->code.size();
        ti.site = s.address;
        ti.span_begin = s.span_begin;
        ti.span_end = s.span_end;
        ti.guest_function = s.function;
        ti.stack_bytes = t->layout.stack_bytes;
        ti.replacement_begin = t->replacement_begin;
        ti.replacement_end = t->replacement_end;
        if (ti.stack_bytes) {
          ti.prolog_size = t->layout.prolog_end;
          ti.alloc_begin = t->layout.alloc_begin;
          ti.alloc_end = t->layout.alloc_end;
          ti.saves_flags = t->layout.saves_flags;
          ti.epilog_begin = t->layout.epilog_begin;
          ti.epilog_end = t->layout.epilog_end;
        }
        e.trampolines.push_back(ti);
        // Site: jmp rel32 to the trampoline, NOP fill to the end of the span (no branch target lies inside).
        const uint64_t span = s.span_end - s.span_begin;
        if (!rel32_reachable(s.span_begin + kMinSpan, at))
          return make_error("trampoline out of rel32 reach of the site", s.span_begin);
        std::vector<uint8_t> w(static_cast<size_t>(span));
        const int32_t rel = static_cast<int32_t>(static_cast<int64_t>(at - (s.span_begin + kMinSpan)));
        w[0] = 0xE9;  // JMP rel32 (Intel SDM Vol. 2A, JMP: E9 cd)
        std::memcpy(w.data() + 1, &rel, 4);
        if (span > kMinSpan && !ZYAN_SUCCESS(ZydisEncoderNopFill(w.data() + kMinSpan, w.size() - kMinSpan)))
          return make_error("NOP fill failed", s.span_begin);
        e.image_writes.push_back({s.span_begin, std::move(w)});
        off += t->code.size();
        break;
      }
    }
  }
  e.code_bytes = off;
  std::sort(e.image_writes.begin(), e.image_writes.end(),
            [](const ImageWrite& a, const ImageWrite& b) { return a.address < b.address; });

  // ---- data area ----
  PatchData hdr{};
  std::fill(std::begin(hdr.ones), std::end(hdr.ones), 1.0f);
  hdr.temp_mxcsr = kTempMxcsr;
  hdr.tsc_mult = kTscMultIdentity;
  hdr.cpuid_count = static_cast<uint32_t>(plan.cpuid_profile.size());
  std::memcpy(e.region.data() + e.data_offset, &hdr, sizeof hdr);
  uint64_t at = e.data_offset + sizeof hdr;
  for (const auto& c : plan.cpuid_profile) {
    const CpuidEntry ce{c.leaf, c.subleaf, c.eax, c.ebx, c.ecx, c.edx, c.match_subleaf ? 1u : 0u, 0};
    std::memcpy(e.region.data() + at, &ce, sizeof ce);
    at += sizeof ce;
  }
  return e;
}

// ------------------------------------------------------------------------------------------------------------
// JSON
// ------------------------------------------------------------------------------------------------------------

json::Value PatchPlan::to_json() const {
  using json::Value;
  Value j = Value::object();
  const PatchCounts c = counts();
  Value cj = Value::object();
  cj["sites"] = c.sites;
  cj["inline_rewrite"] = c.inline_rewrite;
  cj["trampoline"] = c.trampoline;
  cj["veh_trap"] = c.veh_trap;
  cj["refused"] = c.refused;
  Value bk = Value::object();
  for (const auto& [k, v] : c.by_kind) bk[k] = v;
  cj["by_kind"] = std::move(bk);
  j["counts"] = std::move(cj);
  j["trampoline_bytes_upper_bound"] = trampoline_bytes_upper_bound;
  j["data_bytes"] = data_bytes;
  j["region_bytes"] = region_bytes();
  j["guest_has_red_zone"] = guest_has_red_zone;
  j["sse4a_emulated"] = sse4a_emulated;
  j["cpuid_profile_entries"] = static_cast<uint64_t>(cpuid_profile.size());
  Value arr = Value::array();
  for (const auto& s : sites) {
    Value o = Value::object();
    o["address"] = hex_addr(s.address);
    o["length"] = static_cast<unsigned>(s.length);
    o["mnemonic"] = s.mnemonic;
    o["text"] = s.text;
    o["finding"] = s.finding;
    o["kind"] = std::string(to_string(s.kind));
    o["method"] = std::string(to_string(s.method));
    if (s.function) o["function"] = hex_addr(s.function);
    if (s.block) o["block"] = hex_addr(s.block);
    if (s.method != PatchMethod::Refused) {
      o["span_begin"] = hex_addr(s.span_begin);
      o["span_end"] = hex_addr(s.span_end);
    }
    if (s.method == PatchMethod::Trampoline) {
      Value mv = Value::array();
      for (auto a : s.moved) mv.push(hex_addr(a));
      o["moved"] = std::move(mv);
      o["trampoline_bytes"] = s.trampoline_bytes;
    }
    if (!s.reason.empty()) o["reason"] = s.reason;
    arr.push(std::move(o));
  }
  j["sites"] = std::move(arr);
  return j;
}

json::Value emitted_to_json(const EmittedPatches& e) {
  using json::Value;
  Value j = Value::object();
  j["region_base"] = hex_addr(e.region_base);
  j["region_bytes"] = static_cast<uint64_t>(e.region.size());
  j["code_bytes"] = e.code_bytes;
  j["data_offset"] = e.data_offset;
  Value tr = Value::array();
  for (const auto& t : e.trampolines) {
    Value o = Value::object();
    o["site"] = hex_addr(t.site);
    o["begin"] = hex_addr(t.begin);
    o["end"] = hex_addr(t.end);
    o["guest_function"] = hex_addr(t.guest_function);
    o["stack_bytes"] = t.stack_bytes;
    o["prolog_size"] = t.prolog_size;
    o["alloc_begin"] = t.alloc_begin;
    o["alloc_end"] = t.alloc_end;
    o["replacement_begin"] = t.replacement_begin;
    o["replacement_end"] = t.replacement_end;
    o["saves_flags"] = t.saves_flags;
    o["epilog_begin"] = t.epilog_begin;
    o["epilog_end"] = t.epilog_end;
    tr.push(std::move(o));
  }
  j["trampolines"] = std::move(tr);
  Value w = Value::array();
  for (const auto& iw : e.image_writes) {
    Value o = Value::object();
    o["address"] = hex_addr(iw.address);
    o["bytes"] = bytes_hex(iw.bytes);
    w.push(std::move(o));
  }
  j["image_writes"] = std::move(w);
  Value v = Value::array();
  for (const auto& s : e.veh_sites) {
    Value o = Value::object();
    o["address"] = hex_addr(s.address);
    o["length"] = s.length;
    v.push(std::move(o));
  }
  j["veh_sites"] = std::move(v);
  return j;
}

}  // namespace vi::recomp
