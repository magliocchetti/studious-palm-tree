// SSE4a bridging tests: EXTRQ/INSERTQ reference models (known answers + an independent bit-by-bit model)
// and the vectored-exception bridge executing REAL EXTRQ/INSERTQ machine code on this Intel CPU, which
// raises #UD (STATUS_ILLEGAL_INSTRUCTION). If the CPU unexpectedly supports SSE4a, native results are
// compared with the model instead.
#include <windows.h>

#include <Zydis/Zydis.h>

#include <cstdio>
#include <cstring>
#include <vector>

#include "vi/core/test.h"
#include "vi/recomp/decoder.h"
#include "vi/recomp/exec_buffer.h"
#include "vi/recomp/sse4a.h"

using namespace vi::recomp;
using namespace vi::recomp::sse4a;

namespace {

uint64_t splitmix(uint64_t& s) {
  uint64_t z = (s += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

// Independent model: literal bit-by-bit transcription of the APM text (defined inputs only).
U128 extrq_bits(U128 d, unsigned length, unsigned index) {
  unsigned len = length & 63, idx = index & 63;
  if (len == 0) len = 64;
  uint64_t out = 0;
  for (unsigned i = 0; i < len; ++i) out |= ((d.lo >> (idx + i)) & 1ull) << i;
  d.lo = out;  // bits [63:len] cleared
  return d;
}
U128 insertq_bits(U128 d, U128 s, unsigned length, unsigned index) {
  unsigned len = length & 63, idx = index & 63;
  if (len == 0) len = 64;
  for (unsigned i = 0; i < len; ++i) {
    const uint64_t bit = (s.lo >> i) & 1ull;
    d.lo = (d.lo & ~(1ull << (idx + i))) | (bit << (idx + i));
  }
  return d;
}

// Machine-code stubs (Win64 ABI: rcx = dst xmm image (in/out), rdx = src xmm image, r8 = scratch for
// callee-saved xmm8/xmm9). EXTRQ/INSERTQ bytes follow the APM encodings in sse4a.h.
constexpr uint8_t kLoadX0[] = {0xF3, 0x0F, 0x6F, 0x01};   // movdqu xmm0, [rcx]
constexpr uint8_t kLoadX1[] = {0xF3, 0x0F, 0x6F, 0x0A};   // movdqu xmm1, [rdx]
constexpr uint8_t kStoreX0[] = {0xF3, 0x0F, 0x7F, 0x01};  // movdqu [rcx], xmm0

std::vector<uint8_t> stub_imm(bool insert, uint8_t len, uint8_t idx) {
  std::vector<uint8_t> s(kLoadX0, kLoadX0 + 4);
  if (insert) {
    s.insert(s.end(), kLoadX1, kLoadX1 + 4);
    s.insert(s.end(), {0xF2, 0x0F, 0x78, 0xC1, len, idx});  // insertq xmm0, xmm1, len, idx
  } else {
    s.insert(s.end(), {0x66, 0x0F, 0x78, 0xC0, len, idx});  // extrq xmm0, len, idx  (/0)
  }
  s.insert(s.end(), kStoreX0, kStoreX0 + 4);
  s.push_back(0xC3);
  return s;
}
std::vector<uint8_t> stub_reg(bool insert) {
  std::vector<uint8_t> s(kLoadX0, kLoadX0 + 4);
  s.insert(s.end(), kLoadX1, kLoadX1 + 4);
  s.insert(s.end(), {static_cast<uint8_t>(insert ? 0xF2 : 0x66), 0x0F, 0x79, 0xC1});  // xmm0, xmm1
  s.insert(s.end(), kStoreX0, kStoreX0 + 4);
  s.push_back(0xC3);
  return s;
}
// Same with xmm8/xmm9 (REX.R/REX.B) to exercise register decoding; saves/restores the callee-saved regs.
std::vector<uint8_t> stub_reg_high(bool insert) {
  return {0xF3, 0x45, 0x0F, 0x7F, 0x00,              // movdqu [r8], xmm8
          0xF3, 0x45, 0x0F, 0x7F, 0x48, 0x10,        // movdqu [r8+16], xmm9
          0xF3, 0x44, 0x0F, 0x6F, 0x01,              // movdqu xmm8, [rcx]
          0xF3, 0x44, 0x0F, 0x6F, 0x0A,              // movdqu xmm9, [rdx]
          static_cast<uint8_t>(insert ? 0xF2 : 0x66), 0x45, 0x0F, 0x79, 0xC1,  // extrq/insertq xmm8, xmm9
          0xF3, 0x44, 0x0F, 0x7F, 0x01,              // movdqu [rcx], xmm8
          0xF3, 0x45, 0x0F, 0x6F, 0x00,              // movdqu xmm8, [r8]
          0xF3, 0x45, 0x0F, 0x6F, 0x48, 0x10,        // movdqu xmm9, [r8+16]
          0xC3};
}

using StubFn = void (*)(U128* dst, const U128* src, void* scratch);

struct alignas(16) Scratch {
  uint8_t b[32];
};

// SEH needs a function without C++ unwinding objects.
DWORD call_catching(StubFn fn, U128* d, const U128* s, void* scratch) {
  __try {
    fn(d, s, scratch);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return GetExceptionCode();
  }
  return 0;
}

// Decode every instruction of a stub and return the EXTRQ/INSERTQ one (sanity-checks the hand encodings).
bool find_sse4a(const std::vector<uint8_t>& stub, DecodedInsn& out) {
  Decoder dec;
  size_t off = 0;
  bool found = false;
  while (off < stub.size()) {
    DecodedInsn d;
    if (!dec.decode_full(std::span<const uint8_t>(stub).subspan(off), off, d, true)) return false;
    if (d.zi.mnemonic == ZYDIS_MNEMONIC_EXTRQ || d.zi.mnemonic == ZYDIS_MNEMONIC_INSERTQ) {
      out = d;
      found = true;
    }
    off += d.insn.length;
  }
  return found;
}

}  // namespace

VI_TEST(sse4a_model_known_answers) {
  const U128 v{0x0123456789ABCDEFull, 0xFEDCBA9876543210ull};
  VI_CHECK_EQ(extrq(v, 8, 4).lo, 0xDEull);
  VI_CHECK_EQ(extrq(v, 8, 4).hi, v.hi);           // upper quadword preserved (architecturally undefined)
  VI_CHECK_EQ(extrq(v, 0, 0).lo, v.lo);           // length 0 == 64 bits
  VI_CHECK_EQ(extrq(v, 16, 48).lo, 0x0123ull);
  VI_CHECK_EQ(extrq(v, 1, 63).lo, 0ull);
  VI_CHECK_EQ(extrq(v, 4, 0).lo, 0xFull);
  VI_CHECK_EQ(extrq(v, 64 + 8, 64 + 4).lo, 0xDEull);  // only bits [5:0] of each field are used
  const U128 ones{~0ull, 0x1111};
  const U128 zero{0, 0x2222};
  VI_CHECK_EQ(insertq(ones, zero, 8, 8).lo, 0xFFFFFFFFFFFF00FFull);
  VI_CHECK_EQ(insertq(ones, zero, 8, 8).hi, 0x1111ull);
  VI_CHECK_EQ(insertq(zero, v, 0, 0).lo, v.lo);  // 64-bit field replaces the whole low quadword
  VI_CHECK_EQ(insertq(zero, U128{0xAB, 0}, 4, 60).lo, 0xB000000000000000ull);
  VI_CHECK_EQ(insertq(zero, U128{0xFFFF, 0}, 12, 4).lo, 0xFFF0ull);
  // Register forms: EXTRQ takes len/idx from src[5:0]/src[13:8]; INSERTQ from src[69:64]/src[77:72].
  VI_CHECK_EQ(extrq_reg(v, U128{0x0408, 0}).lo, 0xDEull);
  VI_CHECK_EQ(extrq_reg(v, U128{0xFFFFFFFFFFFFC0C8ull, ~0ull}).lo, extrq(v, 8, 0).lo);  // other bits ignored
  VI_CHECK_EQ(insertq_reg(ones, U128{0, 0x0808}).lo, 0xFFFFFFFFFFFF00FFull);
  VI_CHECK(is_defined(8, 56) && !is_defined(8, 57) && is_defined(0, 0) && !is_defined(0, 1));
}

VI_TEST(sse4a_model_matches_bitwise_reference) {
  uint64_t seed = 42;
  int checked = 0;
  for (unsigned len = 0; len < 64; ++len) {
    for (unsigned idx = 0; idx < 64; ++idx) {
      if (!is_defined(len, idx)) continue;
      for (int k = 0; k < 16; ++k) {
        const U128 d{splitmix(seed), splitmix(seed)}, s{splitmix(seed), splitmix(seed)};
        VI_CHECK(extrq(d, len, idx) == extrq_bits(d, len, idx));
        VI_CHECK(insertq(d, s, len, idx) == insertq_bits(d, s, len, idx));
        const U128 ctl{(uint64_t{idx} << 8) | len | (splitmix(seed) & ~0x3F3Full), (uint64_t{idx} << 8) | len};
        VI_CHECK(extrq_reg(d, ctl) == extrq_bits(d, len, idx));
        VI_CHECK(insertq_reg(d, U128{s.lo, (uint64_t{idx} << 8) | len | (splitmix(seed) & ~0x3F3Full)}) ==
                 insertq_bits(d, s, len, idx));
        ++checked;
      }
    }
  }
  std::printf("    %d defined (len, idx, value) combinations checked\n", checked);
  VI_CHECK(checked > 30000);
}

VI_TEST(sse4a_veh_bridge_on_real_machine_code) {
  const bool native = host_has_sse4a();
  std::printf("    host SSE4a (CPUID 0x80000001:ECX[6]) = %d -> %s\n", native,
              native ? "comparing native execution with the model" : "EXTRQ/INSERTQ raise #UD; VEH emulation");

  // Stubs: 64x64 immediate forms for each instruction, plus register forms (low and high registers).
  ExecBuffer buf(1 << 20);
  VI_REQUIRE(buf.valid());
  std::vector<size_t> ext_imm(64 * 64), ins_imm(64 * 64);
  for (unsigned len = 0; len < 64; ++len)
    for (unsigned idx = 0; idx < 64; ++idx) {
      ext_imm[len * 64 + idx] = buf.append(stub_imm(false, static_cast<uint8_t>(len), static_cast<uint8_t>(idx)));
      ins_imm[len * 64 + idx] = buf.append(stub_imm(true, static_cast<uint8_t>(len), static_cast<uint8_t>(idx)));
    }
  const size_t ext_reg = buf.append(stub_reg(false)), ins_reg = buf.append(stub_reg(true));
  const size_t ext_hi = buf.append(stub_reg_high(false)), ins_hi = buf.append(stub_reg_high(true));
  VI_REQUIRE(ins_hi != SIZE_MAX);

  // The hand-assembled bytes must decode as intended.
  {
    DecodedInsn d;
    VI_REQUIRE(find_sse4a(stub_imm(false, 9, 3), d));
    VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_EXTRQ && d.zi.raw.imm[0].value.u == 9 && d.zi.raw.imm[1].value.u == 3);
    VI_REQUIRE(find_sse4a(stub_imm(true, 9, 3), d));
    VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_INSERTQ && d.ops[0].reg.value == ZYDIS_REGISTER_XMM0 &&
             d.ops[1].reg.value == ZYDIS_REGISTER_XMM1);
    VI_REQUIRE(find_sse4a(stub_reg_high(true), d));
    VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_INSERTQ && d.ops[0].reg.value == ZYDIS_REGISTER_XMM8 &&
             d.ops[1].reg.value == ZYDIS_REGISTER_XMM9);
    std::printf("    stub check: %s\n", d.insn.text.c_str());
    VI_REQUIRE(find_sse4a(stub_reg(false), d));
    VI_CHECK(d.zi.mnemonic == ZYDIS_MNEMONIC_EXTRQ && d.ops[1].type == ZYDIS_OPERAND_TYPE_REGISTER);
  }
  VI_REQUIRE(buf.seal());

  if (!native) {
    VI_REQUIRE(VehBridge::install());
    VehBridge::register_site(buf.data(), buf.size());
  }
  const uint64_t emulated0 = VehBridge::emulated_count();
  uint64_t calls = 0, mismatches = 0;
  uint64_t seed = 0xA11CE;
  alignas(16) Scratch scratch{};
  auto run = [&](size_t off, U128 dst, U128 src, U128 expect) {
    alignas(16) U128 d = dst;
    alignas(16) const U128 s = src;
    buf.fn<StubFn>(off)(&d, &s, &scratch);
    ++calls;
    // VEH emulation preserves the upper quadword; native hardware leaves it undefined -> low only.
    const bool ok = native ? d.lo == expect.lo : d == expect;
    if (!ok && ++mismatches <= 5)
      std::printf("    MISMATCH off=%zu dst=%016llx:%016llx got=%016llx:%016llx want=%016llx:%016llx\n", off,
                  (unsigned long long)dst.hi, (unsigned long long)dst.lo, (unsigned long long)d.hi, (unsigned long long)d.lo,
                  (unsigned long long)expect.hi, (unsigned long long)expect.lo);
  };
  for (unsigned len = 0; len < 64; ++len) {
    for (unsigned idx = 0; idx < 64; ++idx) {
      if (native && !is_defined(len, idx)) continue;  // undefined on hardware
      for (int k = 0; k < 2; ++k) {
        const U128 d{splitmix(seed), splitmix(seed)}, s{splitmix(seed), splitmix(seed)};
        run(ext_imm[len * 64 + idx], d, s, extrq(d, len, idx));
        run(ins_imm[len * 64 + idx], d, s, insertq(d, s, len, idx));
      }
    }
  }
  for (int k = 0; k < 5000; ++k) {
    const unsigned len = static_cast<unsigned>(splitmix(seed) & 63), idx = static_cast<unsigned>(splitmix(seed) & 63);
    if (native && !is_defined(len, idx)) continue;
    const U128 d{splitmix(seed), splitmix(seed)};
    const U128 ectl{(splitmix(seed) & ~0x3F3Full) | (uint64_t{idx} << 8) | len, splitmix(seed)};
    const U128 ictl{splitmix(seed), (splitmix(seed) & ~0x3F3Full) | (uint64_t{idx} << 8) | len};
    run(ext_reg, d, ectl, extrq_reg(d, ectl));
    run(ins_reg, d, ictl, insertq_reg(d, ictl));
    run(ext_hi, d, ectl, extrq_reg(d, ectl));
    run(ins_hi, d, ictl, insertq_reg(d, ictl));
  }
  const uint64_t emulated = VehBridge::emulated_count() - emulated0;
  std::printf("    %llu stub calls, %llu emulated by the VEH, %llu mismatches\n", (unsigned long long)calls,
              (unsigned long long)emulated, (unsigned long long)mismatches);
  VI_CHECK_EQ(mismatches, uint64_t{0});
  if (!native) VI_CHECK_EQ(emulated, calls);  // every call really trapped (#UD) and was emulated

  if (!native) {
    VehBridge::unregister_site(buf.data());
    VehBridge::uninstall();
  }
}

VI_TEST(sse4a_veh_declines_foreign_ud) {
  if (host_has_sse4a()) VI_SKIP("host supports SSE4a natively");
  ExecBuffer buf(4096);
  const std::vector<uint8_t> ud2 = {0x0F, 0x0B, 0xC3};              // ud2; ret
  const std::vector<uint8_t> extrq = stub_imm(false, 8, 4);
  const size_t o_ud2 = buf.append(ud2);
  const size_t o_unreg = buf.append(extrq);  // not registered with the bridge
  VI_REQUIRE(o_unreg != SIZE_MAX && buf.seal());
  VI_REQUIRE(VehBridge::install());
  VehBridge::register_site(buf.data() + o_ud2, ud2.size());
  const uint64_t declined0 = VehBridge::declined_count(), emulated0 = VehBridge::emulated_count();
  alignas(16) U128 d{1, 2};
  alignas(16) const U128 s{3, 4};
  alignas(16) Scratch scratch{};
  // ud2 at a registered site: decoded, not EXTRQ/INSERTQ -> passed on, reaches our SEH handler.
  VI_CHECK_EQ(call_catching(buf.fn<StubFn>(o_ud2), &d, &s, &scratch), static_cast<DWORD>(EXCEPTION_ILLEGAL_INSTRUCTION));
  VI_CHECK_EQ(VehBridge::declined_count() - declined0, uint64_t{1});
  // Real EXTRQ outside any registered site: the bridge must not touch it.
  VI_CHECK_EQ(call_catching(buf.fn<StubFn>(o_unreg), &d, &s, &scratch), static_cast<DWORD>(EXCEPTION_ILLEGAL_INSTRUCTION));
  VI_CHECK_EQ(VehBridge::emulated_count() - emulated0, uint64_t{0});
  VI_CHECK(d.lo == 1 && d.hi == 2);
  VehBridge::unregister_site(buf.data() + o_ud2);
  VehBridge::uninstall();
  VI_CHECK(!VehBridge::installed());
}
