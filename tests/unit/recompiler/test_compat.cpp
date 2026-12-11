// Compatibility scanner tests: synthetic AMD-only / AVX-512 encodings against an explicit Lunar-Lake-like
// host feature list, semantic hazards, host-feature JSON parsing and CPUID detection consistency.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/recomp/compat.h"

using namespace vi::recomp;

namespace {

// Explicit host list modelled on the target (Lion Cove / Skymont): AVX2/FMA/AVX-VNNI/SHA yes;
// no SSE4a / XOP / FMA4 / TBM / AVX-512 / AMX / CLZERO / RDPRU / MONITORX / SVM.
HostFeatures lunar_lake_like() {
  return HostFeatures({"x87", "mmx", "cmov", "cx16", "lahf_lm", "fxsr", "sse", "sse2", "sse3", "ssse3", "sse4.1",
                       "sse4.2", "popcnt", "lzcnt", "movbe", "aes", "pclmulqdq", "avx", "avx2", "fma", "f16c", "bmi1",
                       "bmi2", "adx", "sha", "gfni", "vaes", "vpclmulqdq", "rdrand", "rdseed", "rdpid", "rdtscp",
                       "xsave", "xsavec", "xsaveopt", "xsaves", "clflushopt", "clwb", "movdiri", "movdir64b",
                       "waitpkg", "serialize", "avx-vnni", "fsgsbase", "monitor"});
}

struct Probe {
  const char* label;
  std::vector<uint8_t> bytes;
};

std::vector<Finding> scan_one(const std::vector<uint8_t>& b, const HostFeatures& host) {
  ScanReport r = scan_bytes(b, 0x10000, host);
  return r.findings;
}

const Finding* find_kind(const std::vector<Finding>& v, FindingKind k) {
  for (const auto& f : v)
    if (f.kind == k) return &f;
  return nullptr;
}

}  // namespace

VI_TEST(compat_missing_features_on_intel_host) {
  const HostFeatures host = lunar_lake_like();
  struct Expect {
    Probe p;
    const char* feature;
    Strategy strategy;
  };
  const std::vector<Expect> cases = {
      {{"extrq imm", {0x66, 0x0F, 0x78, 0xC0, 0x08, 0x04}}, "sse4a", Strategy::TrampolinePatch},  // 6 bytes >= 5
      {{"extrq reg", {0x66, 0x0F, 0x79, 0xC1}}, "sse4a", Strategy::TrapAndEmulate},               // 4 bytes < 5
      {{"insertq imm", {0xF2, 0x0F, 0x78, 0xC1, 0x08, 0x04}}, "sse4a", Strategy::TrampolinePatch},
      {{"insertq reg", {0xF2, 0x0F, 0x79, 0xC1}}, "sse4a", Strategy::TrapAndEmulate},
      {{"movntsd", {0xF2, 0x0F, 0x2B, 0x00}}, "sse4a", Strategy::InlineRewrite},
      {{"movntss", {0xF3, 0x0F, 0x2B, 0x00}}, "sse4a", Strategy::InlineRewrite},
      {{"xop vprotb", {0x8F, 0xE8, 0x78, 0xC0, 0xC1, 0x05}}, "xop", Strategy::TrampolinePatch},
      {{"xop vfrczps", {0x8F, 0xE9, 0x78, 0x80, 0xC1}}, "xop", Strategy::TrampolinePatch},
      {{"fma4 vfmaddps", {0xC4, 0xE3, 0x71, 0x68, 0xC2, 0x30}}, "fma4", Strategy::TrampolinePatch},
      {{"tbm blcfill", {0x8F, 0xE9, 0x78, 0x01, 0xC9}}, "tbm", Strategy::TrampolinePatch},
      {{"avx512 zmm", {0x62, 0xF1, 0x75, 0x48, 0xFE, 0xC2}}, "avx512f", Strategy::TrampolinePatch},
      {{"avx512vl xmm", {0x62, 0xF1, 0x75, 0x08, 0xFE, 0xC2}}, "avx512f", Strategy::TrampolinePatch},
      {{"clzero", {0x0F, 0x01, 0xFC}}, "clzero", Strategy::TrapAndEmulate},
      {{"rdpru", {0x0F, 0x01, 0xFD}}, "rdpru", Strategy::Virtualize},
      {{"monitorx", {0x0F, 0x01, 0xFA}}, "monitorx", Strategy::TrapAndEmulate},
      {{"mwaitx", {0x0F, 0x01, 0xFB}}, "monitorx", Strategy::TrapAndEmulate},
      {{"vmrun", {0x0F, 0x01, 0xD8}}, "svm", Strategy::TrapAndEmulate},
  };
  for (const auto& c : cases) {
    auto fs = scan_one(c.p.bytes, host);
    const Finding* m = find_kind(fs, FindingKind::MissingFeature);
    if (!m) {
      std::printf("    [%s] no missing-feature finding\n", c.p.label);
      VI_CHECK(m != nullptr);
      continue;
    }
    std::printf("    [%-14s] %-26s %-12s -> %-8s %s\n", c.p.label, m->text.c_str(), m->isa_set.c_str(),
                m->feature.c_str(), std::string(to_string(m->strategy)).c_str());
    VI_CHECK_EQ(m->feature, std::string(c.feature));
    VI_CHECK(m->strategy == c.strategy);
    VI_CHECK(m->severity == Severity::Error);
    VI_CHECK_EQ(m->address, uint64_t{0x10000});
    VI_CHECK_EQ(m->bytes.size(), c.p.bytes.size());
  }
  // AVX-512VL form must name both requirements.
  {
    Insn in;
    Decoder dec;
    VI_REQUIRE(dec.decode(std::vector<uint8_t>{0x62, 0xF1, 0x75, 0x08, 0xFE, 0xC2}, 0, in));
    auto req = required_features(in);
    VI_CHECK(std::find(req.begin(), req.end(), "avx512vl") != req.end());
    VI_CHECK(std::find(req.begin(), req.end(), "avx512f") != req.end());
  }
}

VI_TEST(compat_supported_instructions_are_clean) {
  const HostFeatures host = lunar_lake_like();
  const std::vector<Probe> clean = {
      {"mov", {0x48, 0x89, 0xC8}},
      {"vpaddd ymm (avx2)", {0xC5, 0xF5, 0xFE, 0xC2}},
      {"vfmadd231ps (fma)", {0xC4, 0xE2, 0x71, 0xB8, 0xC2}},
      {"popcnt", {0xF3, 0x48, 0x0F, 0xB8, 0xC1}},
      {"endbr64", {0xF3, 0x0F, 0x1E, 0xFA}},
      {"pause", {0xF3, 0x90}},
  };
  for (const auto& p : clean) {
    auto fs = scan_one(p.bytes, host);
    for (const auto& f : fs) std::printf("    unexpected [%s]: %s (%s)\n", p.label, f.reason.c_str(), f.feature.c_str());
    VI_CHECK(fs.empty());
  }
  // With SSE4a present (e.g. a Zen host), EXTRQ is no longer a missing feature.
  HostFeatures zen = lunar_lake_like();
  zen.add("sse4a");
  VI_CHECK(scan_one({0x66, 0x0F, 0x78, 0xC0, 0x08, 0x04}, zen).empty());
}

VI_TEST(compat_semantic_hazards) {
  const HostFeatures host = lunar_lake_like();
  struct Expect {
    Probe p;
    const char* cls;
    Strategy strategy;
  };
  const std::vector<Expect> cases = {
      {{"cpuid", {0x0F, 0xA2}}, "cpuid", Strategy::Virtualize},
      {{"rdtsc", {0x0F, 0x31}}, "rdtsc", Strategy::Virtualize},
      {{"rdtscp", {0x0F, 0x01, 0xF9}}, "rdtscp", Strategy::Virtualize},
      {{"rdpid", {0xF3, 0x0F, 0xC7, 0xF8}}, "rdpid", Strategy::Virtualize},
      {{"xgetbv", {0x0F, 0x01, 0xD0}}, "xgetbv", Strategy::Virtualize},
      {{"xsetbv", {0x0F, 0x01, 0xD1}}, "xsetbv", Strategy::TrapAndEmulate},
      {{"syscall", {0x0F, 0x05}}, "syscall", Strategy::HleDispatch},
      {{"sysenter", {0x0F, 0x34}}, "syscall", Strategy::HleDispatch},
      {{"int 0x80", {0xCD, 0x80}}, "int", Strategy::HleDispatch},
      {{"int3", {0xCC}}, "breakpoint", Strategy::TrapAndEmulate},
      {{"mov cr0", {0x0F, 0x22, 0xC0}}, "privileged", Strategy::TrapAndEmulate},
      {{"wrmsr", {0x0F, 0x30}}, "privileged", Strategy::TrapAndEmulate},
      {{"hlt", {0xF4}}, "privileged", Strategy::TrapAndEmulate},
      {{"fs: tls", {0x64, 0x48, 0x8B, 0x04, 0x25, 0x28, 0x00, 0x00, 0x00}}, "tls_segment", Strategy::Virtualize},
      {{"rdfsbase", {0xF3, 0x48, 0x0F, 0xAE, 0xC0}}, "fsgsbase", Strategy::TrapAndEmulate},
  };
  for (const auto& c : cases) {
    auto fs = scan_one(c.p.bytes, host);
    const Finding* h = nullptr;
    for (const auto& f : fs)
      if (f.kind == FindingKind::SemanticHazard && f.feature == c.cls) h = &f;
    if (!h) {
      std::printf("    [%s] missing hazard '%s' (%zu findings)\n", c.p.label, c.cls, fs.size());
      for (const auto& f : fs) std::printf("      got %s / %s\n", f.feature.c_str(), f.reason.c_str());
      VI_CHECK(h != nullptr);
      continue;
    }
    std::printf("    [%-9s] %-28s -> %-11s %s\n", c.p.label, h->text.c_str(), h->feature.c_str(),
                std::string(to_string(h->strategy)).c_str());
    VI_CHECK(h->strategy == c.strategy);
    // Hazards are reported regardless of host support (RDPID/RDTSCP are present on this host).
    VI_CHECK(find_kind(fs, FindingKind::MissingFeature) == nullptr || c.cls == std::string("privileged"));
  }
}

VI_TEST(compat_scan_report_json) {
  const HostFeatures host = lunar_lake_like();
  std::vector<uint8_t> code = {0x66, 0x0F, 0x78, 0xC0, 0x08, 0x04,  // extrq
                               0x0F, 0xA2,                          // cpuid
                               0x48, 0x89, 0xC8,                    // mov
                               0x0F, 0x31,                          // rdtsc
                               0x62, 0xF1, 0x75, 0x48, 0xFE, 0xC2,  // vpaddd zmm
                               0x06,                                // invalid in 64-bit mode
                               0x0F, 0x05};                         // syscall
  ScanReport r = scan_bytes(code, 0x401000, host);
  VI_CHECK_EQ(r.instructions_scanned, uint64_t{6});
  VI_CHECK_EQ(r.undecodable_bytes, uint64_t{1});
  VI_CHECK_EQ(r.findings.size(), size_t{5});
  VI_CHECK_EQ(r.findings.front().address, uint64_t{0x401000});
  auto doc = vi::json::parse(scan_to_json(r).dump());
  VI_REQUIRE(doc.has_value());
  const vi::json::Value* fs = doc->find("findings");
  VI_REQUIRE(fs && fs->as_array() && fs->as_array()->size() == 5);
  const vi::json::Value& f0 = (*fs->as_array())[0];
  VI_REQUIRE(f0.find("strategy") && f0.find("strategy")->as_string() && f0.find("address") &&
             f0.find("address")->as_string());
  VI_CHECK_EQ(*f0.find("strategy")->as_string(), std::string("trampoline-patch"));
  VI_CHECK_EQ(*f0.find("address")->as_string(), std::string("0x401000"));
  const vi::json::Value* summary = doc->find("summary");
  VI_REQUIRE(summary && summary->find("by_kind") && summary->find("by_kind")->find("missing-feature"));
  VI_CHECK(summary->find("by_kind")->find("missing-feature")->as_uint64() == uint64_t{2});
}

VI_TEST(compat_host_feature_json_forms) {
  auto a = HostFeatures::from_json_text(R"(["AVX2", "sse4.1", "Avx-Vnni"])");
  VI_REQUIRE(a.has_value());
  VI_CHECK(a->has("avx2") && a->has("sse4_1") && a->has("SSE4.1") && a->has("avx_vnni"));
  auto b = HostFeatures::from_json_text(R"({"features": {"avx2": true, "sse4a": false}})");
  VI_REQUIRE(b.has_value());
  VI_CHECK(b->has("avx2") && !b->has("sse4a"));
  auto c = HostFeatures::from_json_text(R"({"host_isa": {"features": ["fma", "bmi2"]}, "other": 1})");
  VI_REQUIRE(c.has_value());
  VI_CHECK(c->has("fma") && c->has("bmi2"));
  auto d = HostFeatures::from_json_text(R"({"avx": true, "xop": false})");
  VI_REQUIRE(d.has_value());
  VI_CHECK(d->has("avx") && !d->has("xop"));
  VI_CHECK(!HostFeatures::from_json_text("[").has_value());
  VI_CHECK(!HostFeatures::from_json_text("[]").has_value());
  VI_CHECK(!HostFeatures::from_json_text(R"({"a": tru})").has_value());
  VI_CHECK(!HostFeatures::from_json_text(std::string(200, '[')).has_value());  // depth limit
  VI_CHECK_EQ(HostFeatures::normalize("pni"), std::string("sse3"));
  // vi::runtime::HostIsa-style names (upper case, dots, vendor spellings) map onto scanner names, and the
  // x86-64 baseline (CMOV, x87, ...) is implicit even when the list omits it.
  auto e = HostFeatures::from_json_text(R"({"features": ["SSE4.1", "AVX2", "CMPXCHG16B", "LAHF_SAHF", "AVX_VNNI", "PREFETCHW"]})");
  VI_REQUIRE(e.has_value());
  VI_CHECK(e->has("cx16") && e->has("lahf_lm") && e->has("avx_vnni") && e->has("3dnowprefetch") && e->has("sse4_1"));
  VI_CHECK(e->has("cmov") && e->has("sse2") && !e->has("sse4a"));
  VI_CHECK(scan_one({0x0F, 0x44, 0xC1}, *e).empty());                    // cmove eax, ecx
  VI_CHECK(scan_one({0xF0, 0x48, 0x0F, 0xC7, 0x0E}, *e).empty());        // lock cmpxchg16b [rsi]
  VI_CHECK(!scan_one({0x66, 0x0F, 0x78, 0xC0, 0x08, 0x04}, *e).empty());  // extrq still missing
}

VI_TEST(compat_detected_host_is_consistent) {
  const HostFeatures h = HostFeatures::detect();
  std::string list;
  for (const auto& n : h.names()) list += n + " ";
  std::printf("    detected host features (%zu): %s\n", h.names().size(), list.c_str());
  std::printf("    sse4a=%d xop=%d fma4=%d avx512f=%d avx2=%d fma=%d avx_vnni=%d sha=%d\n", h.has("sse4a"), h.has("xop"),
              h.has("fma4"), h.has("avx512f"), h.has("avx2"), h.has("fma"), h.has("avx_vnni"), h.has("sha"));
  VI_CHECK(h.has("sse2"));  // architectural baseline of x86-64
  if (h.has("avx2")) VI_CHECK(h.has("avx"));
  if (h.has("avx512vl")) VI_CHECK(h.has("avx512f"));
  if (h.has("sse4_2")) VI_CHECK(h.has("sse4_1"));
  // Whatever the machine reports must be self-consistent with the scanner: an instruction needing only
  // detected features yields no missing-feature finding.
  if (h.has("avx2")) VI_CHECK(scan_one({0xC5, 0xF5, 0xFE, 0xC2}, h).empty());
}

// Approximate reciprocals: they execute on Intel, but the tables differ between vendors (relative error only bounded
// by 1.5*2^-12, Intel SDM / felixcloutier.com/x86/rcpps), so they are a semantic hazard, not a missing feature.
// Encodings (Intel SDM Vol. 2B): RCPPS = NP 0F 53 /r, RCPSS = F3 0F 53 /r, RSQRTPS = NP 0F 52 /r,
// RSQRTSS = F3 0F 52 /r; VRCPPS = VEX.128/256.0F.WIG 53 /r, VRCPSS = VEX.LIG.F3.0F.WIG 53 /r,
// VRSQRTPS = VEX.128/256.0F.WIG 52 /r, VRSQRTSS = VEX.LIG.F3.0F.WIG 52 /r (2-byte VEX C5: R=1, vvvv inverted).
VI_TEST(compat_vendor_approx_reciprocal_hazard) {
  const HostFeatures host = lunar_lake_like();
  struct Expect {
    Probe p;
    ZydisMnemonic mn;
    Strategy strategy;
  };
  const std::vector<Expect> cases = {
      {{"rcpps xmm0, xmm1", {0x0F, 0x53, 0xC1}}, ZYDIS_MNEMONIC_RCPPS, Strategy::TrapAndEmulate},
      {{"rcpss xmm0, xmm1", {0xF3, 0x0F, 0x53, 0xC1}}, ZYDIS_MNEMONIC_RCPSS, Strategy::TrapAndEmulate},
      {{"rsqrtps xmm0, xmm1", {0x0F, 0x52, 0xC1}}, ZYDIS_MNEMONIC_RSQRTPS, Strategy::TrapAndEmulate},
      {{"rsqrtss xmm0, xmm1", {0xF3, 0x0F, 0x52, 0xC1}}, ZYDIS_MNEMONIC_RSQRTSS, Strategy::TrapAndEmulate},
      {{"vrcpps xmm0, xmm1", {0xC5, 0xF8, 0x53, 0xC1}}, ZYDIS_MNEMONIC_VRCPPS, Strategy::TrapAndEmulate},
      {{"vrcpps ymm0, ymm1", {0xC5, 0xFC, 0x53, 0xC1}}, ZYDIS_MNEMONIC_VRCPPS, Strategy::TrapAndEmulate},
      {{"vrcpss xmm0, xmm1, xmm2", {0xC5, 0xF2, 0x53, 0xC2}}, ZYDIS_MNEMONIC_VRCPSS, Strategy::TrapAndEmulate},
      {{"vrsqrtps xmm0, xmm1", {0xC5, 0xF8, 0x52, 0xC1}}, ZYDIS_MNEMONIC_VRSQRTPS, Strategy::TrapAndEmulate},
      {{"vrsqrtps ymm0, ymm1", {0xC5, 0xFC, 0x52, 0xC1}}, ZYDIS_MNEMONIC_VRSQRTPS, Strategy::TrapAndEmulate},
      {{"vrsqrtss xmm0, xmm1, xmm2", {0xC5, 0xF2, 0x52, 0xC2}}, ZYDIS_MNEMONIC_VRSQRTSS, Strategy::TrapAndEmulate},
      // >= 5 bytes (memory operands): trampoline-patchable, like every other site (compat.cpp patch_strategy).
      {{"rcpps xmm0, [rip+0x100]", {0x0F, 0x53, 0x05, 0x00, 0x01, 0x00, 0x00}}, ZYDIS_MNEMONIC_RCPPS,
       Strategy::TrampolinePatch},
      {{"rsqrtss xmm9, [rax+0x10]", {0xF3, 0x44, 0x0F, 0x52, 0x48, 0x10}}, ZYDIS_MNEMONIC_RSQRTSS,
       Strategy::TrampolinePatch},
      {{"vrcpps ymm8, [rsp+0x20]", {0xC5, 0x7C, 0x53, 0x44, 0x24, 0x20}}, ZYDIS_MNEMONIC_VRCPPS,
       Strategy::TrampolinePatch},
  };
  Decoder dec;
  for (const auto& c : cases) {
    Insn in;
    VI_REQUIRE(dec.decode(c.p.bytes, 0x10000, in));
    if (in.mnemonic != c.mn || in.length != c.p.bytes.size())
      std::fprintf(stderr, "    %s decodes as %s (%u bytes)\n", c.p.label, std::string(in.mnemonic_text()).c_str(),
                   in.length);
    VI_CHECK(in.mnemonic == c.mn && in.length == c.p.bytes.size());
    const auto found = scan_one(c.p.bytes, host);
    VI_REQUIRE(found.size() == 1);  // a hazard only: AVX is present, so no missing-feature finding
    const Finding& f = found[0];
    VI_CHECK(f.kind == FindingKind::SemanticHazard);
    VI_CHECK_EQ(f.feature, std::string("vendor-approx-reciprocal"));
    VI_CHECK(f.severity == Severity::Warning);
    VI_CHECK(f.strategy == c.strategy);
  }
  // Neighbouring opcodes are not flagged: SQRTPS (0F 51), DIVPS (0F 5E), AVX-512 VRCP14PS is a missing feature.
  VI_CHECK(scan_one({0x0F, 0x51, 0xC1}, host).empty());
  VI_CHECK(scan_one({0x0F, 0x5E, 0xC1}, host).empty());
  const auto rcp14 = scan_one({0x62, 0xF2, 0x7D, 0x48, 0x4C, 0xC1}, host);  // vrcp14ps zmm0, zmm1 (EVEX.512.66.0F38.W0 4C)
  VI_REQUIRE(!rcp14.empty());
  VI_CHECK(rcp14[0].kind == FindingKind::MissingFeature && rcp14[0].feature == "avx512f");
}

// Host-feature JSON goes through vi::json::parse (strict RFC 8259): a leading UTF-8 BOM (Windows PowerShell 5.1
// Out-File) is accepted, duplicate keys and trailing garbage are rejected, and the error carries the byte offset.
VI_TEST(compat_host_feature_json_strict_parser) {
  auto bom = HostFeatures::from_json_text("\xEF\xBB\xBF[\"avx2\", \"sse4.1\"]");
  VI_REQUIRE(bom.has_value());
  VI_CHECK(bom->has("avx2") && bom->has("sse4_1"));
  VI_CHECK(!HostFeatures::from_json_text(R"({"avx2": true, "avx2": false})").has_value());
  VI_CHECK(!HostFeatures::from_json_text(R"(["avx2"] x)").has_value());
  auto bad = HostFeatures::from_json_text(R"(["avx2", ])");
  VI_REQUIRE(!bad.has_value());
  VI_CHECK_EQ(bad.error().offset, uint64_t{9});  // byte 9 is the "]" that cannot follow ","
  VI_CHECK(bad.error().message.find("host feature JSON") != std::string::npos);
}
