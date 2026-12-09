// Decoder wrapper tests: known byte sequences -> mnemonic / flow / target / ISA metadata, Intel text,
// and a decode -> Zydis encoder -> decode round trip.
#include <Zydis/Zydis.h>

#include <cstdio>
#include <string>
#include <vector>

#include "vi/core/test.h"
#include "vi/recomp/decoder.h"

using namespace vi::recomp;

namespace {

struct Case {
  std::vector<uint8_t> bytes;
  uint64_t addr;
  ZydisMnemonic mnemonic;
  FlowKind flow;
  const char* text;  // nullptr = not checked
};

const std::vector<Case>& cases() {
  static const std::vector<Case> c = {
      {{0x48, 0x89, 0xC8}, 0x1000, ZYDIS_MNEMONIC_MOV, FlowKind::Other, "mov rax, rcx"},
      {{0x55}, 0x1000, ZYDIS_MNEMONIC_PUSH, FlowKind::Other, "push rbp"},
      {{0xC3}, 0x1000, ZYDIS_MNEMONIC_RET, FlowKind::Ret, "ret"},
      {{0xE8, 0x10, 0x00, 0x00, 0x00}, 0x1000, ZYDIS_MNEMONIC_CALL, FlowKind::Call, nullptr},
      {{0x0F, 0x85, 0xFA, 0xFF, 0xFF, 0xFF}, 0x2000, ZYDIS_MNEMONIC_JNZ, FlowKind::Jcc, nullptr},
      {{0xEB, 0xFE}, 0x3000, ZYDIS_MNEMONIC_JMP, FlowKind::Jmp, nullptr},
      {{0xFF, 0xE0}, 0x1000, ZYDIS_MNEMONIC_JMP, FlowKind::IndirectJmp, "jmp rax"},
      {{0xFF, 0x15, 0x10, 0x00, 0x00, 0x00}, 0x4000, ZYDIS_MNEMONIC_CALL, FlowKind::IndirectCall, nullptr},
      {{0xCC}, 0x1000, ZYDIS_MNEMONIC_INT3, FlowKind::Int, "int3"},
      {{0xCD, 0x29}, 0x1000, ZYDIS_MNEMONIC_INT, FlowKind::Int, nullptr},
      {{0xCD, 0x80}, 0x1000, ZYDIS_MNEMONIC_INT, FlowKind::Int, nullptr},
      {{0x0F, 0x05}, 0x1000, ZYDIS_MNEMONIC_SYSCALL, FlowKind::Syscall, "syscall"},
      {{0x0F, 0xA2}, 0x1000, ZYDIS_MNEMONIC_CPUID, FlowKind::Other, "cpuid"},
      {{0x0F, 0x31}, 0x1000, ZYDIS_MNEMONIC_RDTSC, FlowKind::Other, "rdtsc"},
      {{0x0F, 0x0B}, 0x1000, ZYDIS_MNEMONIC_UD2, FlowKind::Halt, "ud2"},
      {{0x66, 0x0F, 0x78, 0xC0, 0x08, 0x04}, 0x1000, ZYDIS_MNEMONIC_EXTRQ, FlowKind::Other, nullptr},
      {{0xF2, 0x0F, 0x79, 0xC1}, 0x1000, ZYDIS_MNEMONIC_INSERTQ, FlowKind::Other, "insertq xmm0, xmm1"},
      {{0x48, 0x83, 0xC0, 0xFF}, 0x1000, ZYDIS_MNEMONIC_ADD, FlowKind::Other, nullptr},
      {{0x83, 0xE1, 0xF0}, 0x1000, ZYDIS_MNEMONIC_AND, FlowKind::Other, nullptr},
      {{0x62, 0xF1, 0x75, 0x48, 0xFE, 0xC2}, 0x1000, ZYDIS_MNEMONIC_VPADDD, FlowKind::Other, "vpaddd zmm0, zmm1, zmm2"},
      {{0x48, 0x63, 0x04, 0x81}, 0x1000, ZYDIS_MNEMONIC_MOVSXD, FlowKind::Other, nullptr},
  };
  return c;
}

}  // namespace

VI_TEST(decoder_known_sequences) {
  Decoder dec;
  for (const auto& c : cases()) {
    DecodedInsn d;
    VI_REQUIRE(dec.decode_full(c.bytes, c.addr, d, true));
    const Insn& i = d.insn;
    VI_CHECK_EQ(static_cast<size_t>(i.length), c.bytes.size());
    VI_CHECK_EQ(static_cast<int>(i.mnemonic), static_cast<int>(c.mnemonic));
    VI_CHECK(i.flow == c.flow);
    VI_CHECK_EQ(i.address, c.addr);
    for (size_t k = 0; k < c.bytes.size(); ++k) VI_CHECK_EQ(i.bytes[k], c.bytes[k]);
    if (c.text) VI_CHECK_EQ(i.text, std::string(c.text));
    std::printf("    %-30s -> %s  [%s/%s/%s]\n", bytes_hex(i.byte_span()).c_str(), i.text.c_str(),
                std::string(i.isa_set_text()).c_str(), std::string(i.isa_ext_text()).c_str(),
                std::string(i.category_text()).c_str());
  }
}

VI_TEST(decoder_targets_and_block_semantics) {
  Decoder dec;
  Insn i;
  VI_REQUIRE(dec.decode(std::vector<uint8_t>{0xE8, 0x10, 0, 0, 0}, 0x1000, i));
  VI_CHECK(i.has_target);
  VI_CHECK_EQ(i.target, uint64_t{0x1015});
  VI_CHECK(!i.ends_block() && i.falls_through());
  VI_REQUIRE(dec.decode(std::vector<uint8_t>{0x0F, 0x85, 0xFA, 0xFF, 0xFF, 0xFF}, 0x2000, i));
  VI_CHECK_EQ(i.target, uint64_t{0x2000});
  VI_CHECK(i.ends_block() && i.falls_through());
  VI_REQUIRE(dec.decode(std::vector<uint8_t>{0xEB, 0xFE}, 0x3000, i));
  VI_CHECK_EQ(i.target, uint64_t{0x3000});
  VI_CHECK(i.ends_block() && !i.falls_through());
  VI_REQUIRE(dec.decode(std::vector<uint8_t>{0xFF, 0x15, 0x10, 0, 0, 0}, 0x4000, i));
  VI_CHECK(i.has_mem_slot);
  VI_CHECK_EQ(i.mem_slot, uint64_t{0x4016});
  VI_REQUIRE(dec.decode(std::vector<uint8_t>{0xCC}, 0, i));
  VI_CHECK(i.int_vector == 3 && i.ends_block() && !i.falls_through());
  VI_REQUIRE(dec.decode(std::vector<uint8_t>{0xCD, 0x29}, 0, i));
  VI_CHECK(i.int_vector == 0x29 && i.ends_block());
  VI_REQUIRE(dec.decode(std::vector<uint8_t>{0xCD, 0x80}, 0, i));
  VI_CHECK(i.int_vector == 0x80 && !i.ends_block() && i.falls_through());
  VI_REQUIRE(dec.decode(std::vector<uint8_t>{0x0F, 0x0B}, 0, i));
  VI_CHECK(i.ends_block() && !i.falls_through());
}

VI_TEST(decoder_isa_metadata) {
  Decoder dec;
  DecodedInsn d;
  VI_REQUIRE(dec.decode_full(std::vector<uint8_t>{0x66, 0x0F, 0x78, 0xC0, 0x08, 0x04}, 0, d));
  VI_CHECK(d.insn.isa_set == ZYDIS_ISA_SET_SSE4A);
  VI_CHECK(d.insn.isa_ext == ZYDIS_ISA_EXT_SSE4A);
  // Raw immediates in encoding order: imm[0] = field length, imm[1] = bit index (APM).
  VI_CHECK_EQ(d.zi.raw.imm[0].value.u, uint64_t{8});
  VI_CHECK_EQ(d.zi.raw.imm[1].value.u, uint64_t{4});
  VI_CHECK(d.ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && d.ops[0].reg.value == ZYDIS_REGISTER_XMM0);
  VI_REQUIRE(dec.decode_full(std::vector<uint8_t>{0x62, 0xF1, 0x75, 0x48, 0xFE, 0xC2}, 0, d));
  VI_CHECK(d.insn.isa_set == ZYDIS_ISA_SET_AVX512F_512);
  // Immediates are sign-extended to the operand size (the lifter relies on this).
  VI_REQUIRE(dec.decode_full(std::vector<uint8_t>{0x48, 0x83, 0xC0, 0xFF}, 0, d));
  VI_CHECK(d.ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE);
  VI_CHECK_EQ(d.ops[1].imm.value.u, ~0ull);
  VI_REQUIRE(dec.decode_full(std::vector<uint8_t>{0x83, 0xE1, 0xF0}, 0, d));
  VI_CHECK_EQ(d.ops[1].imm.value.u & 0xFFFFFFFFull, uint64_t{0xFFFFFFF0});
  VI_CHECK_EQ(d.ops[0].size, uint16_t{32});
}

VI_TEST(decoder_rejects_invalid_and_truncated) {
  Decoder dec;
  Insn i;
  VI_CHECK(!dec.decode(std::vector<uint8_t>{}, 0, i));
  VI_CHECK(!dec.decode(std::vector<uint8_t>{0x06}, 0, i));              // push es: invalid in 64-bit mode
  VI_CHECK(!dec.decode(std::vector<uint8_t>{0xE8, 0x00, 0x00}, 0, i));  // truncated rel32
  std::vector<uint8_t> too_long(15, 0x66);
  too_long.push_back(0x90);  // 16 bytes > architectural 15-byte limit
  VI_CHECK(!dec.decode(too_long, 0, i));
  const std::vector<uint8_t> nop15 = {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0, 0, 0, 0, 0};
  VI_REQUIRE(dec.decode(nop15, 0, i));
  VI_CHECK_EQ(static_cast<int>(i.length), 15);
  VI_CHECK(i.mnemonic == ZYDIS_MNEMONIC_NOP);
}

VI_TEST(decoder_encoder_round_trip) {
  Decoder dec;
  int checked = 0;
  for (const auto& c : cases()) {
    DecodedInsn d;
    VI_REQUIRE(dec.decode_full(c.bytes, c.addr, d, true));
    ZydisEncoderRequest req;
    VI_REQUIRE(ZYAN_SUCCESS(
        ZydisEncoderDecodedInstructionToEncoderRequest(&d.zi, d.ops, d.zi.operand_count_visible, &req)));
    uint8_t buf[ZYDIS_MAX_INSTRUCTION_LENGTH];
    ZyanUSize len = sizeof buf;
    VI_REQUIRE(ZYAN_SUCCESS(ZydisEncoderEncodeInstruction(&req, buf, &len)));
    DecodedInsn d2;
    VI_REQUIRE(dec.decode_full(std::span<const uint8_t>(buf, len), c.addr, d2, true));
    // Semantic identity: the re-encoded instruction prints identically (the encoder may pick a different
    // but equivalent encoding, e.g. 8B vs 89 for reg-reg mov).
    VI_CHECK_EQ(d2.insn.text, d.insn.text);
    VI_CHECK_EQ(static_cast<int>(d2.insn.mnemonic), static_cast<int>(d.insn.mnemonic));
    if (d2.insn.has_target || d.insn.has_target) VI_CHECK_EQ(d2.insn.target, d.insn.target);
    ++checked;
  }
  VI_CHECK_EQ(checked, static_cast<int>(cases().size()));
}

VI_TEST(decoder_register_helpers) {
  VI_CHECK_EQ(gpr_index(ZYDIS_REGISTER_RAX), 0);
  VI_CHECK_EQ(gpr_index(ZYDIS_REGISTER_AH), 0);
  VI_CHECK(is_high8(ZYDIS_REGISTER_AH) && !is_high8(ZYDIS_REGISTER_AL));
  VI_CHECK_EQ(gpr_index(ZYDIS_REGISTER_SPL), 4);
  VI_CHECK_EQ(gpr_index(ZYDIS_REGISTER_R15D), 15);
  VI_CHECK_EQ(gpr_index(ZYDIS_REGISTER_XMM0), -1);
  VI_CHECK_EQ(gpr_index(ZYDIS_REGISTER_RIP), -1);
  VI_CHECK_EQ(reg_width(ZYDIS_REGISTER_EAX), 32u);
  VI_CHECK_EQ(reg_width(ZYDIS_REGISTER_R9W), 16u);
  VI_CHECK_EQ(bytes_hex(std::vector<uint8_t>{0x66, 0x0F, 0x78}), std::string("66 0f 78"));
}
