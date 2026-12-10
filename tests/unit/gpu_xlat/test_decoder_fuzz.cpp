// test_decoder_fuzz: 100000 seeded random words through decode_one (plus identifier-biased words that reach the
// operand decoder and the formatter, and random byte streams through decode_stream). Correctness only: no crash,
// no exception, never a size beyond the bytes given, never more than kMaxOperands operands. Deterministic seeds.
#include <cstdio>
#include <random>
#include <vector>

#include "gpu_xlat_test_util.h"
#include "vi/gpu_xlat/decoder.h"
#include "vi/gpu_xlat/isa.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;

namespace {

constexpr size_t kRandomWords = 100000;

struct Stats {
  size_t ok = 0;
  size_t err = 0;
};

void check_one(std::span<const uint8_t> buf, Stats& st) {
  auto r = decode_one(buf, 0x1000);
  if (!r) {
    VI_CHECK(!r.error().message.empty());
    VI_CHECK_EQ(r.error().pc, uint64_t{0x1000});
    ++st.err;
    return;
  }
  ++st.ok;
  VI_CHECK(r->size >= 4 && r->size % 4 == 0);
  VI_CHECK(r->size <= buf.size());
  VI_CHECK(r->nops <= kMaxOperands);
  VI_CHECK(r->name != nullptr && r->name[0] != '\0');
  const std::string text = format(*r);
  VI_CHECK(!text.empty());
  for (size_t i = 0; i < r->nops; ++i) {
    const Operand& o = r->ops[i];
    VI_CHECK(o.dwords >= 1);
    if (o.kind == OperandKind::Vgpr) VI_CHECK(o.index < 256);
  }
}

}  // namespace

VI_TEST(decoder_fuzz_random_words) {
  require_tables();
  std::mt19937_64 rng(0x5EED0001u);
  Stats st;
  std::vector<uint8_t> buf(kMaxInstructionDwords * 4);
  for (size_t n = 0; n < kRandomWords; ++n) {
    for (auto& b : buf) b = static_cast<uint8_t>(rng());
    // Remaining length 0..20 bytes, including lengths that are not a multiple of 4.
    const size_t len = static_cast<size_t>(rng() % (buf.size() + 1));
    check_one(std::span<const uint8_t>(buf.data(), len), st);
  }
  std::printf("    random words: %zu decoded, %zu rejected\n", st.ok, st.err);
  VI_CHECK_EQ(st.ok + st.err, kRandomWords);
  VI_CHECK(st.ok > 0);  // the space is dense enough that random words do decode
}

VI_TEST(decoder_fuzz_identifier_biased) {
  require_tables();
  const isa::Tables& t = *isa::rdna2_tables();
  std::mt19937_64 rng(0x5EED0002u);
  Stats st;
  std::vector<uint8_t> buf(kMaxInstructionDwords * 4);
  for (size_t n = 0; n < kRandomWords; ++n) {
    for (auto& b : buf) b = static_cast<uint8_t>(rng());
    // Keep random operand bits but force a real identifier so the operand decoder and formatter run.
    const isa::Encoding& e = t.encodings[rng() % t.encodings.size()];
    if (e.nidentifiers == 0) continue;
    const uint32_t id = t.identifiers[e.first_identifier + rng() % e.nidentifiers];
    uint32_t w0 = static_cast<uint32_t>(buf[0]) | buf[1] << 8 | buf[2] << 16 | static_cast<uint32_t>(buf[3]) << 24;
    w0 = (w0 & ~e.match_mask) | id;
    for (int i = 0; i < 4; ++i) buf[i] = static_cast<uint8_t>(w0 >> (8 * i));
    const size_t len = (rng() % 4 == 0) ? static_cast<size_t>(rng() % (buf.size() + 1)) : buf.size();
    check_one(std::span<const uint8_t>(buf.data(), len), st);
  }
  std::printf("    identifier-biased words: %zu decoded, %zu rejected\n", st.ok, st.err);
  VI_CHECK(st.ok > kRandomWords / 4);
}

VI_TEST(decoder_fuzz_streams) {
  require_tables();
  std::mt19937_64 rng(0x5EED0003u);
  size_t ok = 0;
  for (size_t n = 0; n < 2000; ++n) {
    std::vector<uint8_t> buf(static_cast<size_t>(rng() % 257));
    for (auto& b : buf) b = static_cast<uint8_t>(rng());
    auto r = decode_stream(buf, 0x2000);
    if (!r) {
      VI_CHECK(r.error().pc >= 0x2000 && r.error().pc <= 0x2000 + buf.size());
      continue;
    }
    ++ok;
    size_t covered = 0;
    for (const auto& in : *r) {
      VI_CHECK_EQ(in.pc, 0x2000 + covered);
      covered += in.size;
    }
    VI_CHECK_EQ(covered, buf.size());
  }
  std::printf("    streams: %zu of 2000 decoded completely\n", ok);
}

// Truncation is an error, never a read past the end: every prefix shorter than a valid instruction is rejected.
VI_TEST(decoder_fuzz_truncation) {
  require_tables();
  // v_add3_u32 v4, s6, v4, 0x3c6ef360 (k03 corpus): VOP3 + literal = 12 bytes.
  const uint8_t vop3_lit[] = {0x04, 0x00, 0x6D, 0xD7, 0x06, 0x08, 0xFE, 0x03, 0x60, 0xF3, 0x6E, 0x3C};
  auto full = decode_one(vop3_lit);
  VI_REQUIRE(full.has_value());
  VI_CHECK_EQ(full->size, uint8_t{12});
  for (size_t len = 0; len < sizeof vop3_lit; ++len) {
    auto r = decode_one(std::span<const uint8_t>(vop3_lit, len));
    VI_CHECK(!r.has_value());
  }
}
