// Lifter rejection / hygiene tests on a synthetic PE-like image (no execution of lifted code here; the
// end-to-end native-vs-lifted comparison is test_lift_diff):
//  * an instruction whose bytes are patched by a base relocation (absolute VA in `mov r64, imm64`) must be
//    rejected, never lifted with the preferred-base value, and the rejection must propagate to callers;
//  * names taken from the image (untrusted export names) must not be able to inject code into the
//    generated C++ through comments.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "vi/core/test.h"
#include "vi/recomp/cfg.h"
#include "vi/recomp/lifter_c.h"

using namespace vi::recomp;

namespace {

constexpr uint64_t kBase = 0x140000000, S = kBase + 0x1000;
constexpr uint32_t kRelBasedDir64 = 10;  // IMAGE_REL_BASED_DIR64 (winnt.h)
const char* const kEvilName = "evil\n#error injected by export name\\";

Image synthetic_image() {
  std::vector<uint8_t> code(0x100, 0xCC);
  auto put = [&](size_t off, std::initializer_list<uint8_t> b) { std::copy(b.begin(), b.end(), code.begin() + off); };
  auto put64 = [&](size_t off, uint64_t v) { std::memcpy(code.data() + off, &v, 8); };
  auto call_rel = [&](size_t off, size_t target) {
    const int32_t rel = static_cast<int32_t>(static_cast<int64_t>(target) - static_cast<int64_t>(off + 5));
    code[off] = 0xE8;
    std::memcpy(code.data() + off + 1, &rel, 4);
  };
  // 0x00 reloc_fn: mov rax, imm64 (absolute VA, DIR64 relocation at +2); ret
  put(0x00, {0x48, 0xB8});
  put64(0x02, S + 0xF0);
  put(0x0A, {0xC3});
  // 0x20 plain_fn: identical bytes, no relocation (a constant that merely looks like an address)
  put(0x20, {0x48, 0xB8});
  put64(0x22, S + 0xF0);
  put(0x2A, {0xC3});
  // 0x40 caller: call 0x60; ret
  call_rel(0x40, 0x60);
  put(0x45, {0xC3});
  // 0x60 evil-named export: mov eax, 42; ret
  put(0x60, {0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3});
  // 0x80 caller_of_reloc: call 0x00; ret
  call_rel(0x80, 0x00);
  put(0x85, {0xC3});

  Image img;
  img.format = ImageFormat::Pe64;
  img.machine = "x86-64";
  img.type = "dll";
  img.image_base = kBase;
  img.data = std::move(code);
  Section s;
  s.name = ".text";
  s.vaddr = S;
  s.vsize = 0x100;
  s.file_offset = 0;
  s.file_size = 0x100;
  s.perms = kPermR | kPermX;
  s.mapped = true;
  img.sections.push_back(s);
  Segment g;
  g.type = 1;
  g.vaddr = S;
  g.vsize = 0x100;
  g.file_offset = 0;
  g.file_size = 0x100;
  g.perms = kPermR | kPermX;
  g.loadable = true;
  img.segments.push_back(g);
  img.relocations.push_back({S + 0x02, kRelBasedDir64, 0, {}});
  img.relocations.push_back({S + 0x2B, kRelBasedDir64, 0, {}});  // right after plain_fn's ret: no overlap
  Export e;
  e.name = kEvilName;
  e.ordinal = 1;
  e.addr = S + 0x60;
  img.exports.push_back(e);
  return img;
}

Result<LiftResult> lift(const Image& img, const std::vector<LiftRoot>& roots) {
  CfgOptions o;
  o.only_extra_roots = true;
  for (const auto& r : roots) o.extra_roots.push_back(r.addr);
  const Program p = recover_cfg(img, o);
  return lift_functions(img, p, roots);
}

const LiftedFunctionReport* report(const LiftResult& r, uint64_t entry) {
  for (const auto& f : r.functions)
    if (f.entry == entry) return &f;
  return nullptr;
}

}  // namespace

VI_TEST(lifter_rejects_relocated_immediates) {
  const Image img = synthetic_image();
  auto r = lift(img, {{"reloc_fn", S + 0x00}, {"plain_fn", S + 0x20}, {"caller_of_reloc", S + 0x80}});
  VI_REQUIRE(r.has_value());
  const LiftedFunctionReport* rel = report(*r, S + 0x00);
  const LiftedFunctionReport* plain = report(*r, S + 0x20);
  const LiftedFunctionReport* caller = report(*r, S + 0x80);
  VI_REQUIRE(rel && plain && caller);
  std::printf("    reloc_fn: lifted=%d (%s)\n    caller_of_reloc: lifted=%d (%s)\n", rel->lifted, rel->diagnostic.c_str(),
              caller->lifted, caller->diagnostic.c_str());
  VI_CHECK(!rel->lifted);
  VI_CHECK(rel->diagnostic.find("relocation") != std::string::npos);
  VI_CHECK(plain->lifted);  // same bytes without a relocation: a plain constant, lifted as such
  VI_CHECK(!caller->lifted);
  VI_CHECK(caller->diagnostic.find("rejected function") != std::string::npos);
  // The relocated function has no body in the generated source; the plain one has.
  VI_CHECK(r->source.find("static void f_140001000(GuestCpu& c) {") == std::string::npos);
  VI_CHECK(r->source.find("static void f_140001020(GuestCpu& c) {") != std::string::npos);
}

VI_TEST(lifter_sanitizes_untrusted_names_in_comments) {
  const Image img = synthetic_image();
  auto r = lift(img, {{"caller", S + 0x40}});
  VI_REQUIRE(r.has_value());
  const LiftedFunctionReport* callee = report(*r, S + 0x60);
  VI_REQUIRE(callee);
  VI_CHECK_EQ(callee->name, std::string(kEvilName));  // the report keeps the real name
  VI_CHECK(callee->lifted);
  const std::string& src = r->source;
  // No line of the generated C++ may start with the injected directive, and no comment may end in a
  // line-splicing backslash.
  VI_CHECK(src.find("\n#error") == std::string::npos);
  VI_CHECK(src.find("\\\n") == std::string::npos);
  VI_CHECK(src.find("evil?#error injected by export name?") != std::string::npos);
  // The function table still carries the exact name as an escaped string literal.
  VI_CHECK(src.find("\"evil\\012#error injected by export name\\\\\"") != std::string::npos);
}
