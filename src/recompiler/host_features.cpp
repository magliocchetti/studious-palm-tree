// HostFeatures: canonical feature-name set + CPUID-based detection of the running machine.
#include <intrin.h>

#include <algorithm>
#include <cctype>

#include "vi/core/json_read.h"
#include "vi/recomp/compat.h"

namespace vi::recomp {

HostFeatures::HostFeatures(const std::vector<std::string>& names) {
  for (const auto& n : names) add(n);
}

std::string HostFeatures::normalize(std::string_view name) {
  std::string s;
  s.reserve(name.size());
  for (char c : name) {
    if (c == '-' || c == '.' || c == ' ') s += '_';
    else s += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  // Aliases: Linux /proc/cpuinfo spellings, vendor names and vi::runtime::HostIsa names
  // (e.g. "SSE4.1", "CMPXCHG16B", "LAHF_SAHF", "PREFETCHW" = CPUID 80000001h:ECX[8]).
  if (s == "pni") return "sse3";
  if (s == "abm") return "lzcnt";
  if (s == "sse41") return "sse4_1";
  if (s == "sse42") return "sse4_2";
  if (s == "mwaitx") return "monitorx";
  if (s == "fpu") return "x87";
  if (s == "cmpxchg16b") return "cx16";
  if (s == "lahf_sahf") return "lahf_lm";
  if (s == "prefetchw") return "3dnowprefetch";
  if (s == "avxvnni") return "avx_vnni";
  return s;
}

// The x86-64 architectural baseline every 64-bit CPU implements (psABI "x86-64" level). Treated as
// present even when a feature list omits it (vi::runtime::HostIsa does not list CMOV/MMX/x87/FXSR).
static bool is_x86_64_baseline(std::string_view n) {
  return n == "x87" || n == "cmov" || n == "cx8" || n == "mmx" || n == "fxsr" || n == "sse" || n == "sse2" ||
         n == "syscall" || n == "lm";
}

bool HostFeatures::has(std::string_view name) const {
  const std::string n = normalize(name);
  return is_x86_64_baseline(n) || names_.count(n) != 0;
}
void HostFeatures::add(std::string_view name) {
  if (!name.empty()) names_.insert(normalize(name));
}
void HostFeatures::remove(std::string_view name) { names_.erase(normalize(name)); }

json::Value HostFeatures::to_json() const {
  json::Value a = json::Value::array();
  for (const auto& n : names_) a.push(n);
  return a;
}

namespace {

struct Regs {
  int a, b, c, d;
};
Regs cpuid(int leaf, int sub = 0) {
  int r[4] = {};
  __cpuidex(r, leaf, sub);
  return {r[0], r[1], r[2], r[3]};
}
bool bit(int v, int b) { return (static_cast<unsigned>(v) >> b) & 1u; }

}  // namespace

HostFeatures HostFeatures::detect() {
  HostFeatures h;
  const Regs l0 = cpuid(0);
  const int max_leaf = l0.a;
  const Regs l1 = cpuid(1);
  auto add_if = [&](bool cond, const char* name) {
    if (cond) h.add(name);
  };
  // Leaf 1 EDX / ECX.
  add_if(bit(l1.d, 0), "x87");
  add_if(bit(l1.d, 4), "tsc");
  add_if(bit(l1.d, 8), "cx8");
  add_if(bit(l1.d, 15), "cmov");
  add_if(bit(l1.d, 19), "clflush");
  add_if(bit(l1.d, 23), "mmx");
  add_if(bit(l1.d, 24), "fxsr");
  add_if(bit(l1.d, 25), "sse");
  add_if(bit(l1.d, 26), "sse2");
  add_if(bit(l1.c, 0), "sse3");
  add_if(bit(l1.c, 1), "pclmulqdq");
  add_if(bit(l1.c, 3), "monitor");
  add_if(bit(l1.c, 5), "vmx");
  add_if(bit(l1.c, 6), "smx");
  add_if(bit(l1.c, 9), "ssse3");
  add_if(bit(l1.c, 13), "cx16");
  add_if(bit(l1.c, 19), "sse4_1");
  add_if(bit(l1.c, 20), "sse4_2");
  add_if(bit(l1.c, 22), "movbe");
  add_if(bit(l1.c, 23), "popcnt");
  add_if(bit(l1.c, 25), "aes");
  add_if(bit(l1.c, 26), "xsave");
  add_if(bit(l1.c, 30), "rdrand");

  // OS-enabled state components (XCR0): AVX needs XMM|YMM (bits 1,2); AVX-512 needs opmask|ZMM_Hi256|
  // Hi16_ZMM (bits 5..7); AMX needs XTILECFG|XTILEDATA (bits 17,18).
  unsigned long long xcr0 = 0;
  if (bit(l1.c, 27)) xcr0 = _xgetbv(0);  // OSXSAVE
  const bool os_avx = (xcr0 & 0x6) == 0x6;
  const bool os_avx512 = os_avx && (xcr0 & 0xE0) == 0xE0;
  const bool os_amx = (xcr0 & 0x60000) == 0x60000;
  add_if(os_avx && bit(l1.c, 28), "avx");
  add_if(os_avx && bit(l1.c, 12), "fma");
  add_if(os_avx && bit(l1.c, 29), "f16c");

  if (max_leaf >= 7) {
    const Regs l7 = cpuid(7, 0);
    add_if(bit(l7.b, 0), "fsgsbase");
    add_if(bit(l7.b, 2), "sgx");
    add_if(bit(l7.b, 3), "bmi1");
    add_if(bit(l7.b, 4), "hle");
    add_if(os_avx && bit(l7.b, 5), "avx2");
    add_if(bit(l7.b, 8), "bmi2");
    add_if(bit(l7.b, 9), "erms");
    add_if(bit(l7.b, 10), "invpcid");
    add_if(bit(l7.b, 11), "rtm");
    add_if(bit(l7.b, 14), "mpx");
    add_if(os_avx512 && bit(l7.b, 16), "avx512f");
    add_if(os_avx512 && bit(l7.b, 17), "avx512dq");
    add_if(bit(l7.b, 18), "rdseed");
    add_if(bit(l7.b, 19), "adx");
    add_if(bit(l7.b, 20), "smap");
    add_if(os_avx512 && bit(l7.b, 21), "avx512_ifma");
    add_if(bit(l7.b, 23), "clflushopt");
    add_if(bit(l7.b, 24), "clwb");
    add_if(bit(l7.b, 25), "pt");
    add_if(os_avx512 && bit(l7.b, 26), "avx512pf");
    add_if(os_avx512 && bit(l7.b, 27), "avx512er");
    add_if(os_avx512 && bit(l7.b, 28), "avx512cd");
    add_if(bit(l7.b, 29), "sha");
    add_if(os_avx512 && bit(l7.b, 30), "avx512bw");
    add_if(os_avx512 && bit(l7.b, 31), "avx512vl");
    add_if(bit(l7.c, 0), "prefetchwt1");
    add_if(os_avx512 && bit(l7.c, 1), "avx512_vbmi");
    add_if(bit(l7.c, 3), "pku");
    add_if(bit(l7.c, 5), "waitpkg");
    add_if(os_avx512 && bit(l7.c, 6), "avx512_vbmi2");
    add_if(bit(l7.c, 7), "cet_ss");
    add_if(bit(l7.c, 8), "gfni");
    add_if(os_avx && bit(l7.c, 9), "vaes");
    add_if(os_avx && bit(l7.c, 10), "vpclmulqdq");
    add_if(os_avx512 && bit(l7.c, 11), "avx512_vnni");
    add_if(os_avx512 && bit(l7.c, 12), "avx512_bitalg");
    add_if(os_avx512 && bit(l7.c, 14), "avx512_vpopcntdq");
    add_if(bit(l7.c, 22), "rdpid");
    add_if(bit(l7.c, 23), "keylocker");
    add_if(bit(l7.c, 25), "cldemote");
    add_if(bit(l7.c, 27), "movdiri");
    add_if(bit(l7.c, 28), "movdir64b");
    add_if(bit(l7.c, 29), "enqcmd");
    add_if(bit(l7.c, 30), "sgx_lc");
    add_if(os_avx512 && bit(l7.d, 2), "avx512_4vnniw");
    add_if(os_avx512 && bit(l7.d, 3), "avx512_4fmaps");
    add_if(bit(l7.d, 5), "uintr");
    add_if(os_avx512 && bit(l7.d, 8), "avx512_vp2intersect");
    add_if(bit(l7.d, 14), "serialize");
    add_if(bit(l7.d, 16), "tsxldtrk");
    add_if(bit(l7.d, 18), "pconfig");
    add_if(bit(l7.d, 20), "cet_ibt");
    add_if(os_amx && bit(l7.d, 22), "amx_bf16");
    add_if(os_avx512 && bit(l7.d, 23), "avx512_fp16");
    add_if(os_amx && bit(l7.d, 24), "amx_tile");
    add_if(os_amx && bit(l7.d, 25), "amx_int8");
    if (l7.a >= 1) {
      const Regs l71 = cpuid(7, 1);
      add_if(os_avx && bit(l71.a, 0), "sha512");
      add_if(os_avx && bit(l71.a, 1), "sm3");
      add_if(os_avx && bit(l71.a, 2), "sm4");
      add_if(bit(l71.a, 3), "rao_int");
      add_if(os_avx && bit(l71.a, 4), "avx_vnni");
      add_if(os_avx512 && bit(l71.a, 5), "avx512_bf16");
      add_if(bit(l71.a, 7), "cmpccxadd");
      add_if(bit(l71.a, 19), "wrmsrns");
      add_if(os_amx && bit(l71.a, 21), "amx_fp16");
      add_if(bit(l71.a, 22), "hreset");
      add_if(os_avx && bit(l71.a, 23), "avx_ifma");
      add_if(bit(l71.a, 27), "msrlist");
      add_if(bit(l71.b, 1), "pbndkb");
      add_if(os_avx && bit(l71.d, 4), "avx_vnni_int8");
      add_if(os_avx && bit(l71.d, 5), "avx_ne_convert");
      add_if(os_avx && bit(l71.d, 10), "avx_vnni_int16");
    }
  }
  if (max_leaf >= 0xD && bit(l1.c, 26)) {
    const Regs ld = cpuid(0xD, 1);
    add_if(bit(ld.a, 0), "xsaveopt");
    add_if(bit(ld.a, 1), "xsavec");
    add_if(bit(ld.a, 3), "xsaves");
  }
  const Regs e0 = cpuid(static_cast<int>(0x80000000u));
  const unsigned max_ext = static_cast<unsigned>(e0.a);
  if (max_ext >= 0x80000001u) {
    const Regs e1 = cpuid(static_cast<int>(0x80000001u));
    add_if(bit(e1.c, 0), "lahf_lm");
    add_if(bit(e1.c, 2), "svm");
    add_if(bit(e1.c, 5), "lzcnt");
    add_if(bit(e1.c, 6), "sse4a");  // EXTRQ/INSERTQ/MOVNTSD/MOVNTSS
    add_if(bit(e1.c, 8), "3dnowprefetch");
    add_if(bit(e1.c, 11), "xop");
    add_if(bit(e1.c, 12), "skinit");
    add_if(bit(e1.c, 15), "lwp");
    add_if(bit(e1.c, 16), "fma4");
    add_if(bit(e1.c, 21), "tbm");
    add_if(bit(e1.c, 29), "monitorx");
    add_if(bit(e1.d, 11), "syscall");
    add_if(bit(e1.d, 20), "nx");
    add_if(bit(e1.d, 27), "rdtscp");
    add_if(bit(e1.d, 29), "lm");
    add_if(bit(e1.d, 31), "3dnow");
  }
  if (max_ext >= 0x80000008u) {
    const Regs e8 = cpuid(static_cast<int>(0x80000008u));
    add_if(bit(e8.b, 0), "clzero");
    add_if(bit(e8.b, 3), "invlpgb");
    add_if(bit(e8.b, 4), "rdpru");
    add_if(bit(e8.b, 8), "mcommit");
    add_if(bit(e8.b, 9), "wbnoinvd");
  }
  if (max_ext >= 0x8000001Fu) {
    const Regs ef = cpuid(static_cast<int>(0x8000001Fu));
    add_if(bit(ef.a, 1), "sev");
    add_if(bit(ef.a, 4), "sev_snp");
  }
  return h;
}

namespace {

// Walks the accepted document forms (see compat.h): a string array, an object with a nested feature list under
// "features" / "host_isa" / "isa" / "host_features" (first key found wins), or a {"name": bool} map.
void collect_names(const json::Value& n, HostFeatures& out, int depth) {
  if (depth > 4) return;
  if (const json::Array* arr = n.as_array()) {
    for (const auto& e : *arr)
      if (const std::string* s = e.as_string()) out.add(*s);
    return;
  }
  const json::Object* obj = n.as_object();
  if (!obj) return;
  for (const char* key : {"features", "host_isa", "isa", "host_features"}) {
    if (const json::Value* sub = n.find(key)) {
      collect_names(*sub, out, depth + 1);
      return;
    }
  }
  for (const auto& [k, v] : *obj)
    if (v.as_bool().value_or(false)) out.add(k);
}

}  // namespace

Result<HostFeatures> HostFeatures::from_json_text(std::string_view text) {
  // Strict RFC 8259 (vi/core/json_read.h): default depth limit 64 and duplicate keys rejected. A leading UTF-8
  // BOM is tolerated because Windows PowerShell 5.1 `Out-File` writes one.
  json::ParseOptions opt;
  opt.allow_bom = true;
  auto doc = json::parse(text, opt);
  if (!doc) return make_error("host feature JSON: " + doc.error().message, doc.error().offset);
  HostFeatures h;
  collect_names(*doc, h, 0);
  if (h.names_.empty()) return make_error("host feature JSON contains no feature names");
  return h;
}

Result<HostFeatures> HostFeatures::from_json_file(const std::string& path) {
  auto bytes = read_file_bytes(path, 16u << 20);
  if (!bytes) return std::unexpected(bytes.error());
  return from_json_text(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()));
}

}  // namespace vi::recomp
