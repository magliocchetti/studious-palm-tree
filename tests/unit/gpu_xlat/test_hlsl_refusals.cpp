// test_hlsl_refusals: constructs the backend cannot translate are refused with an error that names them - never
// translated approximately. A 64-bit LDS atomic (AtomicInt64OnGroupSharedSupported = false), s_setpc_b64 (indirect
// control flow), LDS above the groupshared limit, and work-groups the kernel or D3D12 cannot launch. The synthetic
// code replaces the body of a corpus kernel, so the descriptor and metadata stay real.
#include <cstdio>
#include <string>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/code_object.h"
#include "vi/gpu_xlat/hlsl_emitter.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

constexpr uint32_t kSEndpgm = 0xBF810000u;    // s_endpgm (corpus listings)
constexpr uint32_t kSMovS0Exec = 0xBE80037Eu;  // s_mov_b32 s0, exec_lo (corpus listings): SOP1, OP field bits 15:8
constexpr uint32_t kSMovS0S2 = (kSMovS0Exec & ~0xFFu) | 0x02u;  // SSRC0 = s2: a valid 32- or 64-bit source

code_object::CodeObject corpus_object(const char* kernel) {
  auto co = code_object::parse(read_bytes(corpus_dir() / "out" / (std::string(kernel) + ".o")));
  VI_REQUIRE(co.has_value() && co->kernels.size() == 1);
  return std::move(*co);
}

void set_code(code_object::Kernel& k, const std::vector<uint32_t>& words) {
  k.code.clear();
  for (uint32_t w : words) {
    for (int i = 0; i < 4; ++i) k.code.push_back(static_cast<uint8_t>(w >> (8 * i)));
  }
  k.code_size = k.code.size();
}

std::expected<hlsl::Shader, hlsl::Error> translate_words(code_object::CodeObject& co,
                                                         const std::vector<uint32_t>& words) {
  set_code(co.kernels[0], words);
  return hlsl::translate(co, co.kernels[0]);
}

void expect_refused(const std::expected<hlsl::Shader, hlsl::Error>& r, const char* what, const char* why) {
  VI_REQUIRE(!r.has_value());
  std::printf("    %s -> \"%s\" at 0x%llx\n", what, r.error().message.c_str(),
              static_cast<unsigned long long>(r.error().pc));
  VI_CHECK(r.error().message.find(why) != std::string::npos);
}

// The instruction `words` (one decodable instruction) with its OP field set to `op`, located through the ISA tables.
std::vector<uint32_t> with_opcode(std::vector<uint32_t> words, uint32_t op) {
  std::vector<uint8_t> bytes;
  for (uint32_t w : words) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(w >> (8 * i)));
  }
  auto inst = decode_one(bytes, 0);
  VI_REQUIRE(inst.has_value());
  const isa::Field* f = isa::find_field(*isa::rdna2_tables(), *encoding_of(*inst), isa::FieldId::OP);
  VI_REQUIRE(f != nullptr && f->pad_bits == 0);
  unsigned taken = 0;
  for (uint8_t r = 0; r < f->nranges; ++r) {
    for (unsigned b = 0; b < f->ranges[r].count; ++b, ++taken) {
      const unsigned bit = f->ranges[r].offset + b;
      uint32_t& w = words[bit / 32];
      w = (w & ~(1u << (bit % 32))) | (((op >> taken) & 1u) << (bit % 32));
    }
  }
  return words;
}

// `base` re-encoded with the opcode whose decoded name is `name`.
std::vector<uint32_t> instruction(const std::vector<uint32_t>& base, const char* name) {
  for (uint32_t op = 0; op < 512; ++op) {
    std::vector<uint32_t> w = with_opcode(base, op);
    std::vector<uint8_t> bytes;
    for (uint32_t x : w) {
      for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(x >> (8 * i)));
    }
    auto d = decode_one(bytes, 0);
    if (d && std::string(d->name) == name) return w;
  }
  std::fprintf(stderr, "    no opcode of this encoding decodes to %s\n", name);
  VI_REQUIRE(false);
  return {};
}

// ds_write_b32 v1, v2 (corpus k08_lds_reduce.s line 27, two dwords): a DS encoding to re-target.
const std::vector<uint32_t> kDsWrite = {0xD8340000u, 0x00000201u};

}  // namespace

VI_TEST(hlsl_refuses_64bit_lds_atomic) {
  require_tables();
  code_object::CodeObject co = corpus_object("k08_lds_reduce");
  for (const char* name : {"DS_ADD_U64", "DS_MIN_RTN_I64", "DS_CMPST_B64"}) {
    std::vector<uint32_t> words = instruction(kDsWrite, name);
    words.push_back(kSEndpgm);
    auto r = translate_words(co, words);
    expect_refused(r, name, "64-bit LDS atomics are not supported");
    VI_CHECK(r.error().message.find(name) != std::string::npos);
    VI_CHECK_EQ(r.error().pc, co.kernels[0].code_vaddr);
  }
  // Controls: a 32-bit LDS atomic and a 64-bit LDS store are not caught by the 64-bit atomic rule (the IR then refuses
  // them for want of semantics).
  for (const char* name : {"DS_ADD_U32", "DS_WRITE_B64"}) {
    std::vector<uint32_t> words = instruction(kDsWrite, name);
    words.push_back(kSEndpgm);
    set_code(co.kernels[0], words);
    VI_CHECK(hlsl::check_translatable(co.kernels[0]).has_value());
    expect_refused(hlsl::translate(co, co.kernels[0]), name, "no semantics");
  }
}

VI_TEST(hlsl_refuses_s_setpc) {
  require_tables();
  code_object::CodeObject co = corpus_object("k00_fill_u32");
  const std::vector<uint32_t> setpc = instruction({kSMovS0S2}, "S_SETPC_B64");
  auto r = translate_words(co, {kSMovS0Exec, setpc[0], kSEndpgm});
  expect_refused(r, "S_SETPC_B64", "indirect control flow");
  VI_CHECK(r.error().message.find("S_SETPC_B64") != std::string::npos);
  VI_CHECK_EQ(r.error().pc, co.kernels[0].code_vaddr + 4);
}

VI_TEST(hlsl_refuses_lds_above_the_limit) {
  require_tables();
  code_object::CodeObject co = corpus_object("k08_lds_reduce");
  code_object::Kernel& k = co.kernels[0];
  hlsl::EmitOptions device_limit;
  device_limit.max_groupshared_bytes = 49152;  // the Arc 140V's MaxGroupSharedMemoryPerGroupCS (hardware profile)

  // RDNA2's 64 KiB maximum exceeds both the default 32 KiB and the device's limit.
  k.kd.group_segment_fixed_size = 65536;
  expect_refused(hlsl::translate(co, k), "LDS 64 KiB, default limit", "exceeds the groupshared limit of 32768");
  expect_refused(hlsl::translate(co, k, device_limit), "LDS 64 KiB, device limit", "exceeds the groupshared limit");

  // 40 KiB: refused under the default limit, accepted as cs_6_10 with [GroupSharedLimit] under the device's limit.
  k.kd.group_segment_fixed_size = 40960;
  expect_refused(hlsl::translate(co, k), "LDS 40 KiB, default limit", "exceeds the groupshared limit of 32768");
  auto sh = hlsl::translate(co, k, device_limit);
  VI_REQUIRE(sh.has_value());
  VI_CHECK_EQ(sh->profile, std::string("cs_6_10"));
  constexpr uint32_t kOverhead = hlsl::kGroupSharedOverheadBytes;  // wave counter + scheduler slots (16 bytes)
  VI_CHECK_EQ(kOverhead, 16u);
  VI_CHECK_EQ(sh->groupshared_bytes, 40960u + kOverhead);
  VI_CHECK(sh->source.find("[GroupSharedLimit(" + std::to_string(40960u + kOverhead) + ")]") != std::string::npos);

  // The emitter's own groupshared words count against the limit too: one LDS word over the boundary is refused, the
  // boundary itself is accepted.
  k.kd.group_segment_fixed_size = hlsl::kDefaultGroupSharedBytes - kOverhead + 4;
  expect_refused(hlsl::translate(co, k), "LDS one word above 32 KiB - overhead", "exceeds the groupshared limit");
  k.kd.group_segment_fixed_size = hlsl::kDefaultGroupSharedBytes;
  expect_refused(hlsl::translate(co, k), "LDS 32 KiB + overhead", "exceeds the groupshared limit");
  k.kd.group_segment_fixed_size = hlsl::kDefaultGroupSharedBytes - kOverhead;
  auto at_limit = hlsl::translate(co, k);
  VI_REQUIRE(at_limit.has_value());
  VI_CHECK_EQ(at_limit->profile, std::string("cs_6_6"));
  VI_CHECK_EQ(at_limit->groupshared_bytes, hlsl::kDefaultGroupSharedBytes);
}

VI_TEST(hlsl_refuses_unlaunchable_workgroups) {
  require_tables();
  code_object::CodeObject co = corpus_object("k00_fill_u32");
  hlsl::EmitOptions o;
  o.workgroup_size = {512, 1, 1};  // .max_flat_workgroup_size of every corpus kernel is 256
  expect_refused(hlsl::translate(co, co.kernels[0], o), "work-group 512", "exceeds the limit");
  o.workgroup_size = {0, 1, 1};
  expect_refused(hlsl::translate(co, co.kernels[0], o), "work-group 0", "empty work-group dimension");
  o.workgroup_size = {16, 16, 1};  // 256 work-items: allowed
  auto sh = hlsl::translate(co, co.kernels[0], o);
  VI_REQUIRE(sh.has_value());
  VI_CHECK_EQ(sh->threads, 256u);
}
