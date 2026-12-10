// CFG recovery tests: synthetic jump-table idioms (Clang-style signed table-relative entries with a
// `ja` bound, MSVC-style unsigned entries reached through `jbe`, constant computed target, unresolved
// load-from-memory jump) and the real MSVC-compiled guest_dll.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "vi/core/json_read.h"
#include "vi/core/test.h"
#include "vi/recomp/cfg.h"

using namespace vi::recomp;

namespace {

constexpr uint64_t kBase = 0x140000000, S = kBase + 0x1000;

Image synthetic_image() {
  std::vector<uint8_t> code(0x200, 0xCC);
  auto put = [&](size_t off, std::initializer_list<uint8_t> b) { std::copy(b.begin(), b.end(), code.begin() + off); };
  auto put32 = [&](size_t off, uint32_t v) { std::memcpy(code.data() + off, &v, 4); };
  // F1 (Clang style): cmp edi,4; ja default; mov eax,edi; lea rcx,[rip+tbl]; movsxd rax,[rcx+rax*4];
  //                   add rax,rcx; jmp rax.  Entries: int32 (case - table).
  put(0x00, {0x83, 0xFF, 0x04});
  put(0x03, {0x77, 0x6B});                                // ja +0x6b -> 0x70
  put(0x05, {0x89, 0xF8});
  put(0x07, {0x48, 0x8D, 0x0D, 0xF2, 0x00, 0x00, 0x00});  // lea rcx, [rip+0xf2] -> 0x100
  put(0x0E, {0x48, 0x63, 0x04, 0x81});
  put(0x12, {0x48, 0x01, 0xC8});
  put(0x15, {0xFF, 0xE0});
  for (int k = 0; k < 5; ++k) put(0x20 + 0x10 * k, {0xB8, static_cast<uint8_t>(k), 0x00, 0x00, 0x00, 0xC3});
  put(0x70, {0x31, 0xC0, 0xC3});
  for (int k = 0; k < 5; ++k) put32(0x100 + 4 * k, static_cast<uint32_t>(static_cast<int32_t>((0x20 + 0x10 * k) - 0x100)));
  // F2 (MSVC style, bound on the taken edge): cmp ecx,2; jbe dispatch; xor eax,eax; ret;
  //   dispatch: lea rdx,[rip+tbl]; mov ecx,ecx; mov eax,[rdx+rcx*4]; add rax,rdx; jmp rax. Entries: uint32.
  put(0x120, {0x83, 0xF9, 0x02});
  put(0x123, {0x76, 0x0B});  // jbe +0x0b -> 0x130
  put(0x125, {0x31, 0xC0, 0xC3});
  put(0x130, {0x48, 0x8D, 0x15, 0x11, 0x00, 0x00, 0x00});  // lea rdx, [rip+0x11] -> 0x148
  put(0x137, {0x89, 0xC9});
  put(0x139, {0x8B, 0x04, 0x8A});
  put(0x13C, {0x48, 0x01, 0xD0});
  put(0x13F, {0xFF, 0xE0});
  for (int k = 0; k < 3; ++k) {
    put32(0x148 + 4 * k, static_cast<uint32_t>(0x160 + 0x10 * k - 0x148));
    put(0x160 + 0x10 * k, {0xB8, static_cast<uint8_t>(10 + k), 0x00, 0x00, 0x00, 0xC3});
  }
  // F3: mov rax, [rcx]; jmp rax  -> genuinely unresolvable.
  put(0x1A0, {0x48, 0x8B, 0x01, 0xFF, 0xE0});
  // F4: lea rax, [rip+9]; jmp rax -> constant computed target 0x1c0 (ret).
  put(0x1B0, {0x48, 0x8D, 0x05, 0x09, 0x00, 0x00, 0x00, 0xFF, 0xE0});
  put(0x1C0, {0xC3});

  Image img;
  img.format = ImageFormat::Pe64;
  img.machine = "x86-64";
  img.image_base = kBase;
  img.data = std::move(code);
  Section s;
  s.name = ".text";
  s.vaddr = S;
  s.vsize = 0x200;
  s.file_offset = 0;
  s.file_size = 0x200;
  s.perms = kPermR | kPermX;
  s.mapped = true;
  img.sections.push_back(s);
  Segment g;
  g.type = 1;
  g.vaddr = S;
  g.vsize = 0x200;
  g.file_offset = 0;
  g.file_size = 0x200;
  g.perms = kPermR | kPermX;
  g.loadable = true;
  img.segments.push_back(g);
  return img;
}

bool has_edge(const Function& f, uint64_t from, uint64_t to, EdgeKind k) {
  return std::any_of(f.edges.begin(), f.edges.end(), [&](const Edge& e) { return e.from == from && e.to == to && e.kind == k; });
}

}  // namespace

VI_TEST(cfg_clang_style_signed_jump_table) {
  Image img = synthetic_image();
  CfgOptions o;
  o.extra_roots = {S + 0x00, S + 0x120, S + 0x1A0, S + 0x1B0};
  Program p = recover_cfg(img, o);
  const Function* f = p.function_at(S);
  VI_REQUIRE(f);
  for (const auto& n : f->notes) std::printf("    note: %s\n", n.c_str());
  VI_CHECK(f->errors.empty());
  VI_CHECK(f->unresolved_jumps.empty());
  VI_REQUIRE(f->jump_tables.size() == 1);
  const JumpTable& jt = f->jump_tables[0];
  VI_CHECK_EQ(jt.jump_addr, S + 0x15);
  VI_CHECK_EQ(jt.table_addr, S + 0x100);
  VI_CHECK_EQ(jt.base, S + 0x100);
  VI_CHECK_EQ(jt.entry_count, 5u);
  VI_CHECK(jt.signed_entries);
  VI_CHECK_EQ(jt.bound_check_addr, S);
  VI_REQUIRE(jt.targets.size() == 5);
  for (int k = 0; k < 5; ++k) {
    VI_CHECK_EQ(jt.targets[static_cast<size_t>(k)], S + 0x20 + 0x10 * static_cast<uint64_t>(k));
    VI_CHECK(has_edge(*f, S + 0x05, jt.targets[static_cast<size_t>(k)], EdgeKind::JumpTable));
    const BasicBlock* b = f->block_at(jt.targets[static_cast<size_t>(k)]);
    VI_REQUIRE(b);
    VI_CHECK(b->term == Terminator::Ret);
  }
  VI_CHECK_EQ(f->blocks.size(), size_t{8});  // entry, dispatch, 5 cases, default
  VI_CHECK(f->block_at(S + 0x05) && f->block_at(S + 0x05)->term == Terminator::JumpTable);
  VI_CHECK(has_edge(*f, S, S + 0x70, EdgeKind::CondTaken));
  VI_CHECK(has_edge(*f, S, S + 0x05, EdgeKind::CondFallthrough));
}

VI_TEST(cfg_msvc_style_unsigned_table_via_jbe) {
  Image img = synthetic_image();
  CfgOptions o;
  o.extra_roots = {S + 0x120};
  Program p = recover_cfg(img, o);
  const Function* f = p.function_at(S + 0x120);
  VI_REQUIRE(f);
  for (const auto& n : f->notes) std::printf("    note: %s\n", n.c_str());
  VI_REQUIRE(f->jump_tables.size() == 1);
  const JumpTable& jt = f->jump_tables[0];
  VI_CHECK_EQ(jt.entry_count, 3u);  // jbe (taken) with imm 2 -> indices 0..2
  VI_CHECK(!jt.signed_entries);
  VI_CHECK_EQ(jt.table_addr, S + 0x148);
  VI_REQUIRE(jt.targets.size() == 3);
  VI_CHECK_EQ(jt.targets[0], S + 0x160);
  VI_CHECK_EQ(jt.targets[2], S + 0x180);
  VI_CHECK(f->unresolved_jumps.empty());
}

VI_TEST(cfg_unresolved_and_constant_indirect_jumps) {
  Image img = synthetic_image();
  CfgOptions o;
  o.extra_roots = {S + 0x1A0, S + 0x1B0};
  Program p = recover_cfg(img, o);
  const Function* f3 = p.function_at(S + 0x1A0);
  VI_REQUIRE(f3);
  VI_REQUIRE(f3->unresolved_jumps.size() == 1);
  VI_CHECK_EQ(f3->unresolved_jumps[0], S + 0x1A3);
  VI_CHECK(!f3->notes.empty());
  VI_CHECK(f3->blocks.back().term == Terminator::IndirectJmp);
  VI_CHECK_EQ(p.stats.unresolved_indirect_jumps, uint64_t{1});
  const Function* f4 = p.function_at(S + 0x1B0);
  VI_REQUIRE(f4);
  VI_REQUIRE(f4->jump_tables.size() == 1);
  VI_CHECK(f4->jump_tables[0].constant_target);
  VI_CHECK_EQ(f4->jump_tables[0].targets.at(0), S + 0x1C0);
  VI_CHECK(f4->block_at(S + 0x1C0) != nullptr);
}

VI_TEST(cfg_guest_dll) {
  auto r = load_image_file(VI_GUEST_DLL_PATH);
  VI_REQUIRE(r.has_value());
  const Image& img = *r;
  Program p = recover_cfg(img);
  const auto& s = p.stats;
  std::printf("    stats: %llu functions, %llu blocks, %llu insns, %llu edges, %llu jump tables (%llu entries), "
              "%llu unresolved jumps, %llu unresolved calls, %llu import calls, %llu tail calls\n",
              (unsigned long long)s.functions, (unsigned long long)s.blocks, (unsigned long long)s.instructions,
              (unsigned long long)s.edges, (unsigned long long)s.jump_tables, (unsigned long long)s.jump_table_entries,
              (unsigned long long)s.unresolved_indirect_jumps, (unsigned long long)s.unresolved_indirect_calls,
              (unsigned long long)s.import_calls, (unsigned long long)s.tail_calls);
  const char* names[] = {"guest_gcd", "guest_fib_iter", "guest_popcount_loop", "guest_collatz_steps",
                         "guest_dense_switch", "guest_checksum", "guest_factorial", "guest_bubble_sort",
                         "guest_gcd3", "guest_mix6", "guest_float_mix"};
  for (const char* n : names) {
    auto a = img.address_of(n);
    VI_REQUIRE(a.has_value());
    const Function* f = p.function_at(*a);
    VI_REQUIRE(f);
    VI_CHECK_EQ(f->name, std::string(n));
    VI_CHECK(f->errors.empty());
    VI_CHECK(f->unresolved_jumps.empty());
    VI_CHECK(f->unresolved_calls.empty());
    VI_CHECK(!f->blocks.empty());
  }
  // The dense switch must be a resolved jump table covering cases 0..11 (+ default elsewhere).
  const Function* sw = p.function_at(*img.address_of("guest_dense_switch"));
  VI_REQUIRE(sw);
  VI_REQUIRE(sw->jump_tables.size() >= 1);
  const JumpTable& jt = sw->jump_tables[0];
  std::printf("    guest_dense_switch: jmp %s table %s entries %u (entry_size %u, %s) bound check %s\n",
              hex_addr(jt.jump_addr).c_str(), hex_addr(jt.table_addr).c_str(), jt.entry_count, jt.entry_size,
              jt.signed_entries ? "signed" : "unsigned", hex_addr(jt.bound_check_addr).c_str());
  VI_CHECK(jt.entry_count >= 12);
  std::vector<uint64_t> uniq(jt.targets);
  std::sort(uniq.begin(), uniq.end());
  uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
  VI_CHECK(uniq.size() >= 10);  // distinct case bodies (the compiler may merge a few)
  for (uint64_t t : jt.targets) VI_CHECK(sw->block_at(t) != nullptr);
  // guest_gcd3 reaches guest_gcd through a direct call or tail call.
  const uint64_t gcd = *img.address_of("guest_gcd");
  const Function* g3 = p.function_at(*img.address_of("guest_gcd3"));
  VI_REQUIRE(g3);
  const bool calls_gcd = std::any_of(g3->calls.begin(), g3->calls.end(), [&](const CallSite& c) { return c.target == gcd; }) ||
                         std::any_of(g3->tail_calls.begin(), g3->tail_calls.end(), [&](auto& t) { return t.second == gcd; });
  VI_CHECK(calls_gcd);
  // JSON export is well-formed and complete.
  const std::string js = cfg_to_json(p, img, true).dump();
  auto doc = vi::json::parse(js);
  VI_REQUIRE(doc.has_value());
  const vi::json::Value* fn = doc->find("functions");
  VI_REQUIRE(fn && fn->as_array());
  VI_CHECK_EQ(fn->as_array()->size(), static_cast<size_t>(s.functions));
  const vi::json::Value* st = doc->find("stats");
  VI_CHECK(st && st->find("jump_tables") && st->find("jump_tables")->as_uint64() == s.jump_tables);
}
