// test_interp_nan_rule: the B2 NaN rule (ir.h) in the interpreter, bit for bit, independent of the host's own NaN
// propagation (x86 SSE returns 0xFFC00000 for an invalid operation and the first operand's payload otherwise; the
// rule must hold whatever the host does). A NaN result of FAdd / FSub / FMul / Fma / FFloor (binary32) and FMul
// (binary16) is the first NaN operand with its quiet bit set, else the default NaN 0xFFC00000 / 0xFE00; results that
// are not NaN are untouched. test_gpu_float_modes checks that the HLSL backend produces the same bits on the device.
#include <cstdio>
#include <cstring>
#include <vector>

#include "sync_kernels.h"
#include "vi/core/test.h"
#include "vi/gpu_xlat/interp.h"
#include "vi/gpu_xlat/ir.h"

using namespace vi::gpu_xlat;
using namespace vi::gpu_xlat::test;
using ir::Op;
using ir::Type;

namespace {

struct Case {
  Op op;
  Type type;
  uint32_t a, b, c;
  uint32_t want;
  const char* what;
};

constexpr Case kCases[] = {
    {Op::FAdd, Type::F32, 0x7FC00001u, 0x3F800000u, 0, 0x7FC00001u, "qNaN + 1: the NaN operand"},
    {Op::FAdd, Type::F32, 0x3F800000u, 0x7F800002u, 0, 0x7FC00002u, "1 + sNaN: quieted"},
    {Op::FAdd, Type::F32, 0xFF800003u, 0x7FC00004u, 0, 0xFFC00003u, "sNaN + qNaN: the first, quieted"},
    {Op::FAdd, Type::F32, 0x3F800000u, 0x40000000u, 0, 0x40400000u, "1 + 2 = 3: no NaN, untouched"},
    {Op::FSub, Type::F32, 0x7F800000u, 0x7F800000u, 0, 0xFFC00000u, "inf - inf: default NaN"},
    {Op::FSub, Type::F32, 0x7F800000u, 0x7FC00009u, 0, 0x7FC00009u, "inf - qNaN"},
    {Op::FMul, Type::F32, 0x00000000u, 0xFF800000u, 0, 0xFFC00000u, "0 * -inf: default NaN"},
    {Op::FMul, Type::F32, 0x7FFFFFFFu, 0xFFFFFFFFu, 0, 0x7FFFFFFFu, "NaN * NaN: the first"},
    {Op::Fma, Type::F32, 0x00000000u, 0x7F800000u, 0x7FC00005u, 0x7FC00005u, "fma(0, inf, qNaN): the NaN addend"},
    {Op::Fma, Type::F32, 0x3F800000u, 0x3F800000u, 0x7F800006u, 0x7FC00006u, "fma(1, 1, sNaN): quieted"},
    {Op::Fma, Type::F32, 0x00000000u, 0x7F800000u, 0x3F800000u, 0xFFC00000u, "fma(0, inf, 1): default NaN"},
    {Op::Fma, Type::F32, 0x7F800000u, 0x3F800000u, 0xFF800000u, 0xFFC00000u, "fma(inf, 1, -inf): default NaN"},
    {Op::FFloor, Type::F32, 0x7F800007u, 0, 0, 0x7FC00007u, "floor(sNaN): quieted"},
    {Op::FFloor, Type::F32, 0x3FC00000u, 0, 0, 0x3F800000u, "floor(1.5) = 1"},
    {Op::FMul, Type::F16, 0x7C01u, 0x3C00u, 0, 0x7E01u, "binary16 sNaN * 1: quieted"},
    {Op::FMul, Type::F16, 0x3C00u, 0xFE10u, 0, 0xFE10u, "binary16 1 * qNaN"},
    {Op::FMul, Type::F16, 0x7C00u, 0x0000u, 0, 0xFE00u, "binary16 inf * 0: default NaN"},
};
constexpr size_t kNumCases = sizeof kCases / sizeof kCases[0];

// One work-group of 32 work-items; every case is computed from constants and stored to out[case] (all lanes store
// the same bits).
ir::Kernel nan_kernel() {
  IrBuilder b("nan_rule", 0);
  b.at(b.block());
  const Prologue p = prologue(b);
  for (size_t i = 0; i < kNumCases; ++i) {
    const Case& c = kCases[i];
    auto operand = [&](uint32_t bits) { return b.add(Op::Bitcast, c.type, {b.c32(bits)}); };
    std::vector<ir::ValueId> args{operand(c.a)};
    if (c.op != Op::FFloor) args.push_back(operand(c.b));
    if (c.op == Op::Fma) args.push_back(operand(c.c));
    const ir::ValueId r = b.add(Op::Bitcast, Type::I32, {b.add(c.op, c.type, args)});
    const ir::ValueId at = b.add(Op::Add, Type::I64, {p.out, b.c64(4 * i)});
    b.add(Op::StoreGlobal, Type::None, {at, r, p.launch}, 0, 4);
  }
  b.end();
  return b.finish();
}

}  // namespace

VI_TEST(interp_nan_rule_bit_exact) {
  const ir::Kernel k = nan_kernel();
  const auto verified = ir::verify(k);
  if (!verified) std::fprintf(stderr, "    verify: %s\n", verified.error().c_str());
  VI_REQUIRE(verified.has_value());
  std::vector<uint8_t> out(kNumCases * 4, 0);
  interp::Memory mem;
  const uint64_t out_va = mem.map(out);
  std::vector<uint8_t> args = sync_kernarg(out_va, 0, 0, 32);
  auto r = interp::run(k, {.grid = {1, 1, 1}, .workgroup_size = {32, 1, 1}}, mem, mem.map(args));
  if (!r) std::fprintf(stderr, "    %s\n", r.error().message.c_str());
  VI_REQUIRE(r.has_value());
  for (size_t i = 0; i < kNumCases; ++i) {
    uint32_t got;
    std::memcpy(&got, out.data() + 4 * i, 4);
    if (got != kCases[i].want) {
      std::fprintf(stderr, "    %s: want 0x%08X got 0x%08X\n", kCases[i].what, kCases[i].want, got);
    }
    VI_CHECK_EQ(got, kCases[i].want);
  }
  std::printf("    %zu NaN-rule cases bit-exact (binary32 add/sub/mul/fma/floor, binary16 mul)\n", kNumCases);
}
