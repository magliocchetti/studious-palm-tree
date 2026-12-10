// recomp_json_check <plan.json>: independent reader for `vi_recomp patch-plan` output (recomp_cli_patch_plan).
// Parses the file with the strict vi::json::parse and checks the report's structure and internal consistency:
// every site has an address/method/kind, the per-method counts match the site list, every trampoline site has a
// span of >= 5 bytes, and the dry-run emission succeeded with one trampoline per trampoline site.
#include <cstdio>
#include <string>
#include <vector>

#include "vi/core/json_read.h"

namespace {

int fail(const char* what) {
  std::fprintf(stderr, "recomp_json_check: FAIL: %s\n", what);
  return 1;
}

uint64_t hex(const vi::json::Value* v) {
  if (!v || !v->as_string()) return 0;
  return std::stoull(*v->as_string(), nullptr, 16);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2) return fail("usage: recomp_json_check <plan.json>");
  std::FILE* f = std::fopen(argv[1], "rb");
  if (!f) return fail("cannot open the plan file");
  std::string text;
  char buf[65536];
  for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
  std::fclose(f);

  auto doc = vi::json::parse(text);
  if (!doc) {
    std::fprintf(stderr, "recomp_json_check: FAIL: %s\n", vi::json::to_string(doc.error()).c_str());
    return 1;
  }
  const vi::json::Value* plan = doc->find("plan");
  if (!plan || !plan->as_object()) return fail("no 'plan' object");
  const vi::json::Value* sites = plan->find("sites");
  const vi::json::Value* counts = plan->find("counts");
  if (!sites || !sites->as_array() || !counts || !counts->as_object()) return fail("plan.sites / plan.counts missing");
  uint64_t n[4] = {};
  const char* methods[4] = {"inline-rewrite", "trampoline", "veh-trap", "refused"};
  for (const auto& s : *sites->as_array()) {
    const vi::json::Value* m = s.find("method");
    if (!s.find("address") || !s.find("kind") || !m || !m->as_string()) return fail("site without address/kind/method");
    bool known = false;
    for (int i = 0; i < 4; ++i)
      if (*m->as_string() == methods[i]) {
        ++n[i];
        known = true;
      }
    if (!known) return fail("unknown method");
    if (*m->as_string() == "trampoline") {
      const uint64_t b = hex(s.find("span_begin")), e = hex(s.find("span_end"));
      if (e < b + 5) return fail("trampoline span shorter than 5 bytes");
      if (!s.find("moved") || !s.find("moved")->as_array() || s.find("moved")->as_array()->empty())
        return fail("trampoline without moved instructions");
    }
    if (*m->as_string() == "refused" && (!s.find("reason") || !s.find("reason")->as_string()))
      return fail("refused site without a reason");
  }
  const char* keys[4] = {"inline_rewrite", "trampoline", "veh_trap", "refused"};
  for (int i = 0; i < 4; ++i) {
    const vi::json::Value* c = counts->find(keys[i]);
    if (!c || c->as_uint64() != n[i]) return fail("counts do not match the site list");
  }
  const vi::json::Value* chk = doc->find("emit_check");
  if (!chk || !chk->find("ok") || chk->find("ok")->as_bool() != true) return fail("emit_check.ok is not true");
  const vi::json::Value* res = chk->find("result");
  const vi::json::Value* tr = res ? res->find("trampolines") : nullptr;
  if (!tr || !tr->as_array() || tr->as_array()->size() != n[1]) return fail("emit_check trampolines != plan");
  std::printf("recomp_json_check: OK (%zu sites: %llu trampoline, %llu inline, %llu veh, %llu refused)\n",
              sites->as_array()->size(), (unsigned long long)n[1], (unsigned long long)n[0], (unsigned long long)n[2],
              (unsigned long long)n[3]);
  return 0;
}
