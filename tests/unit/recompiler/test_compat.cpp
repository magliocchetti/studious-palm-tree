// Compatibility scanner tests: synthetic AMD-only / AVX-512 encodings against an explicit Lunar-Lake-like
// host feature list, semantic hazards, host-feature JSON parsing and CPUID detection consistency.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "vi/core/test.h"
#include "vi/recomp/compat.h"
#include "vi/recomp/mini_json.h"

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
  auto doc = mjson::parse(scan_to_json(r).dump());
  VI_REQUIRE(doc.has_value());
  const mjson::Node* fs = doc->get("findings");
  VI_REQUIRE(fs && fs->arr.size() == 5);
  VI_CHECK_EQ(fs->arr[0].get("strategy")->str, std::string("trampoline-patch"));
  VI_CHECK_EQ(fs->arr[0].get("address")->str, std::string("0x401000"));
  VI_CHECK(doc->get("summary")->get("by_kind")->get("missing-feature")->number == 2.0);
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
