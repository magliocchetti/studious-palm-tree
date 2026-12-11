// test_ir_unknown_opcode: an instruction the decoder knows but no semantics entry covers is a translation error that
// names it and carries its pc - never a silent default. Indirect control flow (s_setpc_b64, s_swappc_b64,
// s_getpc_b64) and a loop back to the kernel's first instruction are refused the same way. The synthetic code
// replaces the body of a corpus kernel, so the descriptor and metadata stay real.
#include <cstdio>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/code_object.h"
#include "vi/gpu_xlat/ir.h"
#include "vi/gpu_xlat/semantics.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

constexpr uint32_t kSEndpgm = 0xBF810000u;    // s_endpgm (corpus listings)
constexpr uint32_t kSMovS0Exec = 0xBE80037Eu;  // s_mov_b32 s0, exec_lo (corpus listings): SOP1, OP field bits 15:8
// The same SOP1 word with SSRC0 = s2 (bits 7:0) and a free OP field: valid for 32- and 64-bit sources alike.
constexpr uint32_t sop1(uint32_t op) { return (kSMovS0Exec & ~0xFFFFu) | (op << 8) | 0x02u; }
// v_cmpx_ne_u32_e32 1, v<n> (corpus k07 0x70 is n = 4: VOPC, VSRC1 bits 16:9) and s_cbranch_execnz to the
// previous instruction (SOPP, SIMM16 = -2: target = pc + 4 + 4 * SIMM16 = pc - 4).
constexpr uint32_t cmpx_ne_1(uint32_t vgpr) { return 0x7DAA0081u | (vgpr << 9); }
constexpr uint32_t kExecnzToPrevious = 0xBF89FFFEu;

code_object::CodeObject corpus_object() {
  const vi::json::Value manifest = corpus_manifest();
  const auto& k0 = (*manifest.find("kernels")->as_array())[0];
  auto co = code_object::parse(read_bytes(corpus_dir() / *k0.find("object")->find("path")->as_string()));
  VI_REQUIRE(co.has_value() && co->kernels.size() == 1);
  return std::move(*co);
}

// The sop1() word that decodes to `name`.
uint32_t sop1_word(const char* name) {
  for (uint32_t op = 0; op < 256; ++op) {
    const uint32_t w = sop1(op);
    const uint8_t bytes[4] = {uint8_t(w), uint8_t(w >> 8), uint8_t(w >> 16), uint8_t(w >> 24)};
    auto d = decode_one(bytes, 0);
    if (d && std::string(d->name) == name) return w;
  }
  std::fprintf(stderr, "    no SOP1 opcode decodes to %s\n", name);
  VI_REQUIRE(false);
  return 0;
}

std::expected<ir::Kernel, ir::Error> translate_words(code_object::CodeObject& co, const std::vector<uint32_t>& words) {
  code_object::Kernel& k = co.kernels[0];
  k.code.clear();
  for (uint32_t w : words) {
    for (int i = 0; i < 4; ++i) k.code.push_back(static_cast<uint8_t>(w >> (8 * i)));
  }
  k.code_size = k.code.size();
  return ir::translate(co, k);
}

void expect_refused(code_object::CodeObject& co, const std::vector<uint32_t>& words, const char* name, uint64_t pc,
                    const char* why) {
  auto r = translate_words(co, words);
  VI_REQUIRE(!r.has_value());
  std::printf("    %s -> \"%s\" at 0x%llx\n", name, r.error().message.c_str(),
              static_cast<unsigned long long>(r.error().pc));
  VI_CHECK(r.error().message.find(name) != std::string::npos);
  VI_CHECK(r.error().message.find(why) != std::string::npos);
  VI_CHECK_EQ(r.error().pc, pc);
}

}  // namespace

VI_TEST(ir_unknown_opcode_is_named) {
  require_tables();
  // S_BREV_B32 decodes (it is an RDNA2 SOP1 instruction) but no corpus kernel uses it, so it has no semantics.
  VI_REQUIRE(ir::find_semantics("S_BREV_B32") == nullptr);
  code_object::CodeObject co = corpus_object();
  const uint32_t brev = sop1_word("S_BREV_B32");
  expect_refused(co, {brev, kSEndpgm}, "S_BREV_B32", 0, "no semantics");
  // Reported at its own pc, after instructions that do translate.
  expect_refused(co, {kSMovS0Exec, kSMovS0Exec, brev, kSEndpgm}, "S_BREV_B32", 8, "no semantics");
  // Control: the same program without it translates.
  auto ok = translate_words(co, {kSMovS0Exec, kSEndpgm});
  if (!ok) std::fprintf(stderr, "    %s\n", ok.error().message.c_str());
  VI_CHECK(ok.has_value());
}

VI_TEST(ir_unknown_opcode_every_table_gap_is_refused) {
  require_tables();
  // Every SOP1 opcode outside the table is refused with its name (no default lowering for any of them).
  code_object::CodeObject co = corpus_object();
  size_t refused = 0;
  for (uint32_t op = 0; op < 256; ++op) {
    const uint32_t w = sop1(op);
    const uint8_t bytes[4] = {uint8_t(w), uint8_t(w >> 8), uint8_t(w >> 16), uint8_t(w >> 24)};
    auto d = decode_one(bytes, 0);
    if (!d || ir::find_semantics(d->name) != nullptr) continue;
    auto r = translate_words(co, {w, kSEndpgm});
    VI_CHECK(!r.has_value());
    if (!r) VI_CHECK(r.error().message.find(d->name) != std::string::npos);
    ++refused;
  }
  std::printf("    %zu SOP1 opcodes without semantics refused by name\n", refused);
  VI_CHECK(refused > 10);
}

VI_TEST(ir_unknown_opcode_indirect_control_flow_refused) {
  require_tables();
  code_object::CodeObject co = corpus_object();
  for (const char* name : {"S_SETPC_B64", "S_SWAPPC_B64", "S_GETPC_B64"}) {
    expect_refused(co, {kSMovS0Exec, sop1_word(name), kSEndpgm}, name, 4, "indirect control flow");
  }
}

VI_TEST(ir_unknown_opcode_loop_to_first_instruction_refused) {
  require_tables();
  code_object::CodeObject co = corpus_object();
  // The entry block is sealed before any block is filled (build.cpp), so it cannot be a loop header. Two reads that
  // would go wrong: v5, which nothing writes (SSA construction would recurse until the stack overflows), and v0,
  // which the launch state defines in the entry block (the loop-carried value would be lost).
  for (uint32_t vgpr : {5u, 0u}) {
    expect_refused(co, {cmpx_ne_1(vgpr), kExecnzToPrevious, kSEndpgm}, "S_CBRANCH_EXECNZ", 4,
                   "branch to the kernel's first instruction");
  }
  // Control: the same loop entered after one instruction translates.
  auto ok = translate_words(co, {kSMovS0Exec, cmpx_ne_1(5), kExecnzToPrevious, kSEndpgm});
  if (!ok) std::fprintf(stderr, "    %s\n", ok.error().message.c_str());
  VI_CHECK(ok.has_value());
}
