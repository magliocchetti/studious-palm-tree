// Replacement code for the compatibility patcher (see include/vi/recomp/patcher.h for the invariants).
// Host: Lunar Lake (Lion Cove + Skymont) has BMI1/BMI2/AVX2/FMA, no AVX-512 (config/hardware_profile.json), so the
// replacements may use PEXT/PDEP/RORX/MULX and VEX encodings.
//
// Flag behaviour relied on below ("Flags Affected" sections, Intel SDM Vol. 2 / felixcloutier.com/x86/...):
//   LEA, MOV, NOT, PUSHFQ, MOVQ, PINSRQ, PXOR, MOVNTDQ, STMXCSR, LDMXCSR and every SSE/AVX data move: none.
//   PEXT, PDEP (/pext, /pdep), RORX (/rorx), MULX (/mulx): "None" (BMI2 was designed for flag-free code).
//   AND, CMP, TEST, ADD, DEC, XOR: write RFLAGS -> only used between the PUSHFQ/POPFQ of a flag-saving frame.
#include "x64_emit.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>

namespace vi::recomp::detail {

// ------------------------------------------------------------------------------------------------------------
// Operands / assembler
// ------------------------------------------------------------------------------------------------------------

Operand reg(ZydisRegister r) {
  Operand o;
  o.op.type = ZYDIS_OPERAND_TYPE_REGISTER;
  o.op.reg.value = r;
  return o;
}

Operand imm(uint64_t v) {
  Operand o;
  o.op.type = ZYDIS_OPERAND_TYPE_IMMEDIATE;
  o.op.imm.u = v;
  return o;
}

Operand mem(ZydisRegister base, int64_t disp, uint16_t size, ZydisRegister index, uint8_t scale) {
  Operand o;
  o.op.type = ZYDIS_OPERAND_TYPE_MEMORY;
  o.op.mem.base = base;
  o.op.mem.index = index;
  o.op.mem.scale = index == ZYDIS_REGISTER_NONE ? 0 : scale;
  o.op.mem.displacement = disp;
  o.op.mem.size = size;
  return o;
}

Operand rip(uint64_t absolute, uint16_t size) {
  return mem(ZYDIS_REGISTER_RIP, static_cast<int64_t>(absolute), size);
}

void Asm::fail(std::string msg) {
  if (error_.empty()) error_ = std::move(msg);
}

void Asm::request(ZydisEncoderRequest& req, const char* what) {
  if (!ok()) return;
  uint8_t buf[ZYDIS_MAX_INSTRUCTION_LENGTH];
  ZyanUSize len = sizeof buf;
  const ZyanStatus st = ZydisEncoderEncodeInstructionAbsolute(&req, buf, &len, pc());
  if (!ZYAN_SUCCESS(st)) {
    char msg[160];
    std::snprintf(msg, sizeof msg, "cannot encode %s (%s) at offset %u: zyan status 0x%08x", what,
                  ZydisMnemonicGetString(req.mnemonic) ? ZydisMnemonicGetString(req.mnemonic) : "?", offset(),
                  static_cast<unsigned>(st));
    fail(msg);
    return;
  }
  code_.insert(code_.end(), buf, buf + len);
}

void Asm::op(ZydisMnemonic m, std::initializer_list<Operand> ops) {
  ZydisEncoderRequest req;
  std::memset(&req, 0, sizeof req);
  req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
  req.mnemonic = m;
  req.operand_count = static_cast<ZyanU8>(ops.size());
  ZyanU8 i = 0;
  for (const auto& o : ops) req.operands[i++] = o.op;
  request(req, "replacement instruction");
}

void Asm::raw(std::span<const uint8_t> bytes) {
  if (ok()) code_.insert(code_.end(), bytes.begin(), bytes.end());
}

Asm::Label Asm::label() {
  labels_.push_back(-1);
  return static_cast<Label>(labels_.size() - 1);
}

void Asm::bind(Label l) { labels_[static_cast<size_t>(l)] = static_cast<int64_t>(code_.size()); }

namespace {

ZydisEncoderRequest branch_request(ZydisMnemonic m, uint64_t target) {
  ZydisEncoderRequest req;
  std::memset(&req, 0, sizeof req);
  req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
  req.mnemonic = m;
  req.branch_type = ZYDIS_BRANCH_TYPE_NONE;
  req.branch_width = ZYDIS_BRANCH_WIDTH_32;  // always rel32: fixed length, independent of the distance
  req.operand_count = 1;
  req.operands[0] = imm(target).op;
  return req;
}

}  // namespace

void Asm::jcc(ZydisMnemonic m, Label l) {
  ZydisEncoderRequest req = branch_request(m, pc());  // placeholder target, patched in finish()
  request(req, "label branch");
  if (ok()) fixups_.push_back({code_.size() - 4, code_.size(), l});
}

void Asm::jmp(Label l) { jcc(ZYDIS_MNEMONIC_JMP, l); }

void Asm::jmp_abs(uint64_t target) {
  ZydisEncoderRequest req = branch_request(ZYDIS_MNEMONIC_JMP, target);
  request(req, "jmp back to the span end (out of rel32 reach?)");
}

bool Asm::finish() {
  if (!ok()) return false;
  for (const auto& f : fixups_) {
    const int64_t target = labels_[static_cast<size_t>(f.label)];
    if (target < 0) {
      fail("unbound label");
      return false;
    }
    const int64_t rel = target - static_cast<int64_t>(f.end);
    const int32_t r32 = static_cast<int32_t>(rel);
    std::memcpy(code_.data() + f.at, &r32, 4);
  }
  return true;
}

DataRefs DataRefs::at(uint64_t b) {
  DataRefs d;
  d.ones = b + offsetof(PatchData, ones);
  d.temp_mxcsr = b + offsetof(PatchData, temp_mxcsr);
  d.tsc_aux = b + offsetof(PatchData, tsc_aux);
  d.tsc_host_base = b + offsetof(PatchData, tsc_host_base);
  d.tsc_guest_base = b + offsetof(PatchData, tsc_guest_base);
  d.tsc_mult = b + offsetof(PatchData, tsc_mult);
  d.tsc_last_raw = b + offsetof(PatchData, tsc_last_raw);
  d.cpuid_count = b + offsetof(PatchData, cpuid_count);
  d.cpuid_table = b + sizeof(PatchData);
  return d;
}

// ------------------------------------------------------------------------------------------------------------
// Stack frame of a replacement
// ------------------------------------------------------------------------------------------------------------
namespace {

constexpr ZydisRegister RSP = ZYDIS_REGISTER_RSP;

// lea rsp,[rsp-(K-8f)] ; [pushfq]  ...  [popfq] ; lea rsp,[rsp+(K-8f)]
// K = round_up(scratch + 8f, 16) (+128 for red-zone guests). The flags slot is the lowest 8 bytes of the K area;
// scratch starts right above it. RSP is constant (guest RSP - K) between prolog_end and epilog_begin.
class Frame {
 public:
  Frame(Asm& a, uint32_t scratch, bool flags, bool red_zone) : a_(a), flags_(flags) {
    const uint32_t need = scratch + (flags ? 8u : 0u);
    k_ = need == 0 ? 0 : (need + 15u) / 16u * 16u + (red_zone ? 128u : 0u);
  }
  uint32_t K() const { return k_; }
  void prolog(StackLayout& l) {
    if (k_ == 0) return;
    l.stack_bytes = k_;
    l.saves_flags = flags_;
    l.alloc_begin = a_.offset();
    a_.op(ZYDIS_MNEMONIC_LEA, {reg(RSP), mem(RSP, -static_cast<int64_t>(k_ - (flags_ ? 8u : 0u)), 8)});
    l.alloc_end = a_.offset();
    if (flags_) a_.op(ZYDIS_MNEMONIC_PUSHFQ, {});
    l.prolog_end = a_.offset();
  }
  void epilog(StackLayout& l) {
    if (k_ == 0) return;
    l.epilog_begin = a_.offset();
    if (flags_) a_.op(ZYDIS_MNEMONIC_POPFQ, {});
    a_.op(ZYDIS_MNEMONIC_LEA, {reg(RSP), mem(RSP, static_cast<int64_t>(k_ - (flags_ ? 8u : 0u)), 8)});
    l.epilog_end = a_.offset();
  }
  Operand slot(uint32_t off, uint16_t size) const {
    return mem(RSP, static_cast<int64_t>((flags_ ? 8u : 0u) + off), size);
  }

 private:
  Asm& a_;
  bool flags_;
  uint32_t k_ = 0;
};

int vec_index(ZydisRegister r) {
  if (r >= ZYDIS_REGISTER_XMM0 && r <= ZYDIS_REGISTER_XMM15) return static_cast<int>(r - ZYDIS_REGISTER_XMM0);
  if (r >= ZYDIS_REGISTER_YMM0 && r <= ZYDIS_REGISTER_YMM15) return static_cast<int>(r - ZYDIS_REGISTER_YMM0);
  return -1;
}

bool is_reg(const ZydisDecodedOperand& op) { return op.type == ZYDIS_OPERAND_TYPE_REGISTER; }
bool is_vec_reg(const ZydisDecodedOperand& op) { return is_reg(op) && vec_index(op.reg.value) >= 0; }

// The site's own memory operand, valid inside the frame: RIP-relative -> absolute, RSP-based -> disp + K.
Result<Operand> site_mem(const DecodedInsn& s, const ZydisDecodedOperand& op, uint64_t site, uint32_t K) {
  if (op.mem.type != ZYDIS_MEMOP_TYPE_MEM) return make_error("unsupported memory operand kind", site);
  if (op.mem.segment == ZYDIS_REGISTER_FS || op.mem.segment == ZYDIS_REGISTER_GS)
    return make_error("FS/GS segment-override memory operand", site);
  if (s.zi.address_width != 64) return make_error("32-bit address-size memory operand", site);
  const uint16_t size = static_cast<uint16_t>(op.size / 8);
  if (op.mem.base == ZYDIS_REGISTER_RIP) {
    ZyanU64 abs = 0;
    if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&s.zi, &op, site, &abs)))
      return make_error("cannot compute RIP-relative address", site);
    return rip(abs, size);
  }
  int64_t disp = op.mem.disp.has_displacement ? op.mem.disp.value : 0;
  if (op.mem.base == ZYDIS_REGISTER_RSP) disp += K;  // RSP moved down by K inside the frame
  if (disp < std::numeric_limits<int32_t>::min() || disp > std::numeric_limits<int32_t>::max())
    return make_error("adjusted displacement out of disp32 range", site);
  return mem(op.mem.base, disp, size, op.mem.index, op.mem.scale);
}

// ---- RCP / RSQRT family ------------------------------------------------------------------------------------
Result<StackLayout> emit_rcp(Asm& a, PatchKind kind, const DecodedInsn& s, uint64_t site, const DataRefs& d,
                             bool red_zone) {
  const ZydisMnemonic mn = s.zi.mnemonic;
  const bool vex = s.zi.encoding == ZYDIS_INSTRUCTION_ENCODING_VEX;
  const bool packed = mn == ZYDIS_MNEMONIC_RCPPS || mn == ZYDIS_MNEMONIC_VRCPPS || mn == ZYDIS_MNEMONIC_RSQRTPS ||
                      mn == ZYDIS_MNEMONIC_VRSQRTPS;
  const bool rsqrt = kind == PatchKind::Rsqrt;
  const bool wide = vex && s.zi.avx.vector_length == 256;
  // Operand layout (Intel order): legacy and VEX packed: (dst, src); VEX scalar: (dst, merge, src).
  const unsigned src_i = (vex && !packed) ? 2u : 1u;
  if (s.zi.operand_count_visible <= src_i) return make_error("unexpected operand count", site);
  const ZydisDecodedOperand& dst = s.ops[0];
  const ZydisDecodedOperand& src = s.ops[src_i];
  const ZydisDecodedOperand* merge = (vex && !packed) ? &s.ops[1] : nullptr;
  if (!is_vec_reg(dst) || (merge && !is_vec_reg(*merge)) ||
      !(is_vec_reg(src) || src.type == ZYDIS_OPERAND_TYPE_MEMORY))
    return make_error("unexpected operand types", site);

  bool used[16] = {};
  used[vec_index(dst.reg.value)] = true;
  if (is_vec_reg(src)) used[vec_index(src.reg.value)] = true;
  if (merge) used[vec_index(merge->reg.value)] = true;
  unsigned temps[2] = {16, 16};
  for (unsigned i = 0, n = 0; i < 16 && n < 2; ++i)
    if (!used[i]) temps[n++] = i;
  const unsigned T = temps[0], U = temps[1];
  const unsigned ntemps = rsqrt ? 2u : 1u;
  const uint16_t tsz = vex ? 32 : 16;  // VEX ops zero the temp's upper YMM half: save all 256 bits

  // Scratch: [0,4) guest MXCSR, temps from 8.
  Frame f(a, 8u + ntemps * tsz, /*flags=*/false, red_zone);
  StackLayout l;
  f.prolog(l);
  Operand S;
  if (src.type == ZYDIS_OPERAND_TYPE_MEMORY) {
    auto m = site_mem(s, src, site, f.K());
    if (!m) return std::unexpected(m.error());
    S = *m;
  } else {
    S = reg(src.reg.value);
  }
  // MXCSR: save the guest value bit for bit, compute under kTempMxcsr (all exceptions masked, DAZ+FTZ, RN),
  // restore. The divisions' sticky flags therefore never reach the guest.
  a.op(ZYDIS_MNEMONIC_STMXCSR, {f.slot(0, 4)});
  a.op(ZYDIS_MNEMONIC_LDMXCSR, {rip(d.temp_mxcsr, 4)});
  for (unsigned t = 0; t < ntemps; ++t) {
    const unsigned r = t == 0 ? T : U;
    if (vex) a.op(ZYDIS_MNEMONIC_VMOVDQU, {f.slot(8 + t * tsz, 32), reg(ymm(r))});
    else a.op(ZYDIS_MNEMONIC_MOVDQU, {f.slot(8 + t * tsz, 16), reg(xmm(r))});
  }
  const ZydisRegister D = dst.reg.value;
  if (!vex) {
    const ZydisRegister xT = xmm(T), xU = xmm(U);
    if (packed && !rsqrt) {         // 1/x, 4 lanes; legacy ops keep the upper YMM halves
      a.op(ZYDIS_MNEMONIC_MOVAPS, {reg(xT), rip(d.ones, 16)});
      a.op(ZYDIS_MNEMONIC_DIVPS, {reg(xT), S});  // legacy m128: same 16-byte alignment rule as RCPPS m128
      a.op(ZYDIS_MNEMONIC_MOVAPS, {reg(D), reg(xT)});
    } else if (packed) {            // 1/sqrt(x)
      a.op(ZYDIS_MNEMONIC_SQRTPS, {reg(xT), S});
      a.op(ZYDIS_MNEMONIC_MOVAPS, {reg(xU), rip(d.ones, 16)});
      a.op(ZYDIS_MNEMONIC_DIVPS, {reg(xU), reg(xT)});
      a.op(ZYDIS_MNEMONIC_MOVAPS, {reg(D), reg(xU)});
    } else if (!rsqrt) {            // scalar: only the low lane of D changes (MOVSS reg,reg merges)
      a.op(ZYDIS_MNEMONIC_MOVSS, {reg(xT), rip(d.ones, 4)});
      a.op(ZYDIS_MNEMONIC_DIVSS, {reg(xT), S});
      a.op(ZYDIS_MNEMONIC_MOVSS, {reg(D), reg(xT)});
    } else {
      a.op(ZYDIS_MNEMONIC_SQRTSS, {reg(xT), S});
      a.op(ZYDIS_MNEMONIC_MOVSS, {reg(xU), rip(d.ones, 4)});
      a.op(ZYDIS_MNEMONIC_DIVSS, {reg(xU), reg(xT)});
      a.op(ZYDIS_MNEMONIC_MOVSS, {reg(D), reg(xU)});
    }
  } else if (packed) {              // VEX.128 writes zero to D[255:128], exactly like VRCPPS xmm
    const ZydisRegister RT = wide ? ymm(T) : xmm(T), RU = wide ? ymm(U) : xmm(U);
    const uint16_t vsz = wide ? 32 : 16;
    if (!rsqrt) {
      a.op(ZYDIS_MNEMONIC_VMOVAPS, {reg(RT), rip(d.ones, vsz)});
      a.op(ZYDIS_MNEMONIC_VDIVPS, {reg(RT), reg(RT), S});
      a.op(ZYDIS_MNEMONIC_VMOVAPS, {reg(D), reg(RT)});
    } else {
      a.op(ZYDIS_MNEMONIC_VSQRTPS, {reg(RT), S});
      a.op(ZYDIS_MNEMONIC_VMOVAPS, {reg(RU), rip(d.ones, vsz)});
      a.op(ZYDIS_MNEMONIC_VDIVPS, {reg(RU), reg(RU), reg(RT)});
      a.op(ZYDIS_MNEMONIC_VMOVAPS, {reg(D), reg(RU)});
    }
  } else {                          // VEX scalar: D[31:0] = f(src[31:0]), D[127:32] = merge[127:32], D[255:128] = 0
    const ZydisRegister xT = xmm(T), xU = xmm(U), M = merge->reg.value;
    if (!rsqrt) {
      a.op(ZYDIS_MNEMONIC_VMOVSS, {reg(xT), rip(d.ones, 4)});
      a.op(ZYDIS_MNEMONIC_VDIVSS, {reg(xT), reg(xT), S});
      a.op(ZYDIS_MNEMONIC_VMOVSS, {reg(D), reg(M), reg(xT)});
    } else {
      a.op(ZYDIS_MNEMONIC_VSQRTSS, {reg(xT), reg(xT), S});
      a.op(ZYDIS_MNEMONIC_VMOVSS, {reg(xU), rip(d.ones, 4)});
      a.op(ZYDIS_MNEMONIC_VDIVSS, {reg(xU), reg(xU), reg(xT)});
      a.op(ZYDIS_MNEMONIC_VMOVSS, {reg(D), reg(M), reg(xU)});
    }
  }
  for (unsigned t = 0; t < ntemps; ++t) {
    const unsigned r = t == 0 ? T : U;
    if (vex) a.op(ZYDIS_MNEMONIC_VMOVDQU, {reg(ymm(r)), f.slot(8 + t * tsz, 32)});
    else a.op(ZYDIS_MNEMONIC_MOVDQU, {reg(xmm(r)), f.slot(8 + t * tsz, 16)});
  }
  a.op(ZYDIS_MNEMONIC_LDMXCSR, {f.slot(0, 4)});
  f.epilog(l);
  return l;
}

// ---- EXTRQ / INSERTQ immediate forms (only planned when the host lacks SSE4a) ---------------------------------
// Field mask M = low_mask(len) << idx (bits above 63 dropped, the sse4a.h model's defined behaviour for
// idx + len > 64). EXTRQ: lo = PEXT(lo, M). INSERTQ: lo = PDEP(PEXT(lo, ~M), ~M) + PDEP(src.lo, M) (the two terms
// have disjoint bits, so LEA's addition is an OR). The upper quadword and the upper YMM half are untouched
// (MOVQ reads and PINSRQ ..., 0 writes only bits 63:0, legacy encodings).
Result<StackLayout> emit_sse4a(Asm& a, bool insert, const DecodedInsn& s, uint64_t site, bool red_zone) {
  if (!(s.zi.raw.imm[0].size == 8 && s.zi.raw.imm[1].size == 8)) return make_error("register form (VEH only)", site);
  if (!is_vec_reg(s.ops[0]) || (insert && !is_vec_reg(s.ops[1])))
    return make_error("unexpected EXTRQ/INSERTQ operands", site);
  const unsigned len = static_cast<unsigned>(s.zi.raw.imm[0].value.u & 0x3F);  // APM: first imm byte = length
  const unsigned idx = static_cast<unsigned>(s.zi.raw.imm[1].value.u & 0x3F);  // second = bit index
  const unsigned L = len == 0 ? 64u : len;
  const uint64_t m = L >= 64 ? ~uint64_t{0} : ((uint64_t{1} << L) - 1);
  const uint64_t M = m << idx;
  const ZydisRegister D = s.ops[0].reg.value;
  const ZydisRegister RAX = ZYDIS_REGISTER_RAX, RCX = ZYDIS_REGISTER_RCX, RDX = ZYDIS_REGISTER_RDX;
  Frame f(a, insert ? 24u : 16u, /*flags=*/false, red_zone);
  StackLayout l;
  f.prolog(l);
  a.op(ZYDIS_MNEMONIC_MOV, {f.slot(0, 8), reg(RAX)});
  a.op(ZYDIS_MNEMONIC_MOV, {f.slot(8, 8), reg(RCX)});
  if (insert) a.op(ZYDIS_MNEMONIC_MOV, {f.slot(16, 8), reg(RDX)});
  a.op(ZYDIS_MNEMONIC_MOVQ, {reg(RAX), reg(D)});
  if (insert) {
    a.op(ZYDIS_MNEMONIC_MOVQ, {reg(RCX), reg(s.ops[1].reg.value)});
    a.op(ZYDIS_MNEMONIC_MOV, {reg(RDX), imm(~M)});
    a.op(ZYDIS_MNEMONIC_PEXT, {reg(RAX), reg(RAX), reg(RDX)});
    a.op(ZYDIS_MNEMONIC_PDEP, {reg(RAX), reg(RAX), reg(RDX)});  // RAX = dst & ~M
    a.op(ZYDIS_MNEMONIC_MOV, {reg(RDX), imm(M)});
    a.op(ZYDIS_MNEMONIC_PDEP, {reg(RCX), reg(RCX), reg(RDX)});  // RCX = (src & m) << idx
    a.op(ZYDIS_MNEMONIC_LEA, {reg(RAX), mem(RAX, 0, 8, RCX, 1)});
  } else {
    a.op(ZYDIS_MNEMONIC_MOV, {reg(RCX), imm(M)});
    a.op(ZYDIS_MNEMONIC_PEXT, {reg(RAX), reg(RAX), reg(RCX)});  // RAX = (dst >> idx) & m
  }
  a.op(ZYDIS_MNEMONIC_PINSRQ, {reg(D), reg(RAX), imm(0)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(RAX), f.slot(0, 8)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(RCX), f.slot(8, 8)});
  if (insert) a.op(ZYDIS_MNEMONIC_MOV, {reg(RDX), f.slot(16, 8)});
  f.epilog(l);
  return l;
}

// ---- CLZERO ------------------------------------------------------------------------------------------------------
// Zeroes the 64-byte line containing rAX (AMD APM Vol. 3, CLZERO) with four non-temporal 16-byte stores. CLZERO is
// weakly ordered (like non-temporal stores), so no SFENCE is added.
Result<StackLayout> emit_clzero(Asm& a, const DecodedInsn& s, uint64_t site, bool red_zone) {
  if (s.zi.attributes & (ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS))
    return make_error("CLZERO with an FS/GS override", site);
  const ZydisRegister RDX = ZYDIS_REGISTER_RDX, X0 = ZYDIS_REGISTER_XMM0;
  Frame f(a, 24, /*flags=*/true, red_zone);  // xmm0 (16) + rdx (8); AND writes flags
  StackLayout l;
  f.prolog(l);
  a.op(ZYDIS_MNEMONIC_MOVDQU, {f.slot(0, 16), reg(X0)});
  a.op(ZYDIS_MNEMONIC_MOV, {f.slot(16, 8), reg(RDX)});
  if (s.zi.address_width == 32) a.op(ZYDIS_MNEMONIC_MOV, {reg(ZYDIS_REGISTER_EDX), reg(ZYDIS_REGISTER_EAX)});
  else a.op(ZYDIS_MNEMONIC_MOV, {reg(RDX), reg(ZYDIS_REGISTER_RAX)});
  a.op(ZYDIS_MNEMONIC_AND, {reg(RDX), imm(static_cast<uint64_t>(-64))});
  a.op(ZYDIS_MNEMONIC_PXOR, {reg(X0), reg(X0)});
  for (int i = 0; i < 4; ++i) a.op(ZYDIS_MNEMONIC_MOVNTDQ, {mem(RDX, 16 * i, 16), reg(X0)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(RDX), f.slot(16, 8)});
  a.op(ZYDIS_MNEMONIC_MOVDQU, {reg(X0), f.slot(0, 16)});
  f.epilog(l);
  return l;
}

// ---- CPUID -------------------------------------------------------------------------------------------------------
// Linear lookup in the data-area table {leaf, subleaf, eax, ebx, ecx, edx, match_subleaf, -} (CpuidEntry). An
// unknown leaf returns zeros. Like CPUID, the 32-bit results zero-extend into RAX/RBX/RCX/RDX.
// CPUID is also a serializing instruction ("CPUID can be executed at any privilege level to serialize instruction
// execution", felixcloutier.com/x86/cpuid; Intel SDM Vol. 3A "Serializing Instructions"), which guests rely on, e.g.
// as the synchronization step of cross-modifying code (Intel SDM Vol. 3A "Handling Self- and Cross-Modifying
// Code"). The replacement therefore still executes the host CPUID first, only for that effect: its four outputs are
// discarded (every path below rewrites EAX/EBX/ECX/EDX) and CPUID writes no flags.
Result<StackLayout> emit_cpuid(Asm& a, const DataRefs& d, bool red_zone) {
  const ZydisRegister RSI = ZYDIS_REGISTER_RSI, RDI = ZYDIS_REGISTER_RDI, EDI = ZYDIS_REGISTER_EDI;
  const ZydisRegister EAX = ZYDIS_REGISTER_EAX, EBX = ZYDIS_REGISTER_EBX, ECX = ZYDIS_REGISTER_ECX,
                      EDX = ZYDIS_REGISTER_EDX;
  Frame f(a, 24, /*flags=*/true, red_zone);  // RSI, RDI, the guest's EAX/ECX across the serializing CPUID
  StackLayout l;
  f.prolog(l);
  a.op(ZYDIS_MNEMONIC_MOV, {f.slot(0, 8), reg(RSI)});
  a.op(ZYDIS_MNEMONIC_MOV, {f.slot(8, 8), reg(RDI)});
  a.op(ZYDIS_MNEMONIC_MOV, {f.slot(16, 4), reg(EAX)});
  a.op(ZYDIS_MNEMONIC_MOV, {f.slot(20, 4), reg(ECX)});
  a.op(ZYDIS_MNEMONIC_CPUID, {});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(EAX), f.slot(16, 4)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(ECX), f.slot(20, 4)});
  a.op(ZYDIS_MNEMONIC_LEA, {reg(RSI), rip(d.cpuid_table, 8)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(EDI), rip(d.cpuid_count, 4)});
  const auto loop = a.label(), next = a.label(), hit = a.label(), miss = a.label(), done = a.label();
  a.bind(loop);
  a.op(ZYDIS_MNEMONIC_TEST, {reg(EDI), reg(EDI)});
  a.jcc(ZYDIS_MNEMONIC_JZ, miss);
  a.op(ZYDIS_MNEMONIC_CMP, {reg(EAX), mem(RSI, offsetof(CpuidEntry, leaf), 4)});
  a.jcc(ZYDIS_MNEMONIC_JNZ, next);
  a.op(ZYDIS_MNEMONIC_CMP, {mem(RSI, offsetof(CpuidEntry, match_subleaf), 4), imm(0)});
  a.jcc(ZYDIS_MNEMONIC_JZ, hit);
  a.op(ZYDIS_MNEMONIC_CMP, {reg(ECX), mem(RSI, offsetof(CpuidEntry, subleaf), 4)});
  a.jcc(ZYDIS_MNEMONIC_JZ, hit);
  a.bind(next);
  a.op(ZYDIS_MNEMONIC_ADD, {reg(RSI), imm(sizeof(CpuidEntry))});
  a.op(ZYDIS_MNEMONIC_DEC, {reg(EDI)});
  a.jmp(loop);
  a.bind(miss);
  for (ZydisRegister r : {EAX, EBX, ECX, EDX}) a.op(ZYDIS_MNEMONIC_XOR, {reg(r), reg(r)});
  a.jmp(done);
  a.bind(hit);
  a.op(ZYDIS_MNEMONIC_MOV, {reg(EAX), mem(RSI, offsetof(CpuidEntry, eax), 4)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(EBX), mem(RSI, offsetof(CpuidEntry, ebx), 4)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(ECX), mem(RSI, offsetof(CpuidEntry, ecx), 4)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(EDX), mem(RSI, offsetof(CpuidEntry, edx), 4)});
  a.bind(done);
  a.op(ZYDIS_MNEMONIC_MOV, {reg(RSI), f.slot(0, 8)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(RDI), f.slot(8, 8)});
  f.epilog(l);
  return l;
}

// ---- RDTSC / RDTSCP ----------------------------------------------------------------------------------------------
// EDX:EAX = guest_base + ((tsc - host_base) * mult >> 32), flag-free and stack-free: RORX/MOV r32 split and join
// the halves, NOT + LEA subtract, MULX multiplies (implicit RDX operand), LEA adds disjoint/modular terms.
Result<StackLayout> emit_rdtsc(Asm& a, bool rdtscp, const DataRefs& d) {
  const ZydisRegister RAX = ZYDIS_REGISTER_RAX, RDX = ZYDIS_REGISTER_RDX, EAX = ZYDIS_REGISTER_EAX,
                      EDX = ZYDIS_REGISTER_EDX;
  a.op(rdtscp ? ZYDIS_MNEMONIC_RDTSCP : ZYDIS_MNEMONIC_RDTSC, {});
  a.op(ZYDIS_MNEMONIC_RORX, {reg(RDX), reg(RDX), imm(32)});         // RDX = hi << 32 (RDX[63:32] was 0)
  a.op(ZYDIS_MNEMONIC_LEA, {reg(RAX), mem(RAX, 0, 8, RDX, 1)});     // RAX = tsc
  a.op(ZYDIS_MNEMONIC_MOV, {rip(d.tsc_last_raw, 8), reg(RAX)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(RDX), rip(d.tsc_host_base, 8)});
  a.op(ZYDIS_MNEMONIC_NOT, {reg(RDX)});
  a.op(ZYDIS_MNEMONIC_LEA, {reg(RDX), mem(RAX, 1, 8, RDX, 1)});     // RDX = tsc + ~base + 1 = tsc - base
  a.op(ZYDIS_MNEMONIC_MULX, {reg(RDX), reg(RAX), rip(d.tsc_mult, 8)});  // RDX:RAX = delta * mult
  a.op(ZYDIS_MNEMONIC_RORX, {reg(RAX), reg(RAX), imm(32)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(EAX), reg(EAX)});                    // RAX = lo >> 32
  a.op(ZYDIS_MNEMONIC_MOV, {reg(EDX), reg(EDX)});
  a.op(ZYDIS_MNEMONIC_RORX, {reg(RDX), reg(RDX), imm(32)});         // RDX = hi << 32
  a.op(ZYDIS_MNEMONIC_LEA, {reg(RAX), mem(RAX, 0, 8, RDX, 1)});     // RAX = product >> 32 (mod 2^64)
  a.op(ZYDIS_MNEMONIC_MOV, {reg(RDX), rip(d.tsc_guest_base, 8)});
  a.op(ZYDIS_MNEMONIC_LEA, {reg(RAX), mem(RAX, 0, 8, RDX, 1)});     // RAX = guest TSC
  a.op(ZYDIS_MNEMONIC_RORX, {reg(RDX), reg(RAX), imm(32)});
  a.op(ZYDIS_MNEMONIC_MOV, {reg(EDX), reg(EDX)});                    // EDX = high half, RDX[63:32] = 0
  a.op(ZYDIS_MNEMONIC_MOV, {reg(EAX), reg(EAX)});                    // EAX = low half,  RAX[63:32] = 0
  if (rdtscp) a.op(ZYDIS_MNEMONIC_MOV, {reg(ZYDIS_REGISTER_ECX), rip(d.tsc_aux, 4)});
  return StackLayout{};
}

}  // namespace

Result<StackLayout> emit_replacement(Asm& a, PatchKind kind, const DecodedInsn& site, uint64_t site_address,
                                     const DataRefs& d, bool red_zone) {
  Result<StackLayout> r = make_error("no replacement for this kind", site_address);
  switch (kind) {
    case PatchKind::Rcp:
    case PatchKind::Rsqrt: r = emit_rcp(a, kind, site, site_address, d, red_zone); break;
    case PatchKind::Extrq: r = emit_sse4a(a, false, site, site_address, red_zone); break;
    case PatchKind::Insertq: r = emit_sse4a(a, true, site, site_address, red_zone); break;
    case PatchKind::Clzero: r = emit_clzero(a, site, site_address, red_zone); break;
    case PatchKind::Cpuid: r = emit_cpuid(a, d, red_zone); break;
    case PatchKind::Rdtsc: r = emit_rdtsc(a, false, d); break;
    case PatchKind::Rdtscp: r = emit_rdtsc(a, true, d); break;
    default: break;
  }
  if (r && !a.ok()) return make_error(a.error(), site_address);
  return r;
}

Result<std::vector<uint8_t>> inline_rewrite_bytes(PatchKind kind, const DecodedInsn& s) {
  const uint64_t at = s.insn.address;
  std::vector<uint8_t> out(s.insn.bytes.begin(), s.insn.bytes.begin() + s.insn.length);
  auto fill = [&](std::initializer_list<uint8_t> head) -> Result<std::vector<uint8_t>> {
    if (head.size() > out.size()) return make_error("instruction shorter than its replacement", at);
    std::vector<uint8_t> r(out.size());
    std::copy(head.begin(), head.end(), r.begin());
    if (r.size() > head.size() && !ZYAN_SUCCESS(ZydisEncoderNopFill(r.data() + head.size(), r.size() - head.size())))
      return make_error("NOP fill failed", at);
    return r;
  };
  switch (kind) {
    // MONITORX arms an address monitor; without MWAITX's wait it has no architectural effect -> 3-byte NOP.
    case PatchKind::MonitorX: return fill({0x0F, 0x1F, 0x00});
    // MWAITX may return at any time (spurious wake-ups are architectural), so PAUSE keeps the guest's spin-wait
    // loop correct; the trailing NOP pads to MWAITX's 3 bytes.
    case PatchKind::MwaitX: return fill({0xF3, 0x90, 0x90});
    case PatchKind::Movnt: {
      // MOVNTSD/MOVNTSS m, xmm = F2/F3 0F 2B /r -> MOVSD/MOVSS m, xmm = F2/F3 0F 11 /r: same prefixes, ModRM, SIB and
      // displacement; only the non-temporal hint is lost.
      const unsigned mo = s.zi.raw.modrm.offset;
      if (mo < 2 || mo >= out.size() || out[mo - 1] != 0x2B || out[mo - 2] != 0x0F)
        return make_error("unexpected MOVNTSD/MOVNTSS encoding", at);
      out[mo - 1] = 0x11;
      return out;
    }
    default: return make_error("no inline rewrite for this kind", at);
  }
}

Result<void> emit_relocated(Asm& a, const DecodedInsn& d, uint64_t original) {
  ZydisEncoderRequest req;
  if (!ZYAN_SUCCESS(ZydisEncoderDecodedInstructionToEncoderRequest(&d.zi, d.ops, d.zi.operand_count_visible, &req)))
    return make_error("cannot convert the instruction to an encoder request", original);
  // CS/DS/ES/SS overrides are ignored in 64-bit mode (Intel SDM Vol. 1, 3.3.7.1) and the encoder rejects them.
  constexpr ZydisInstructionAttributes kLegacySeg = ZYDIS_ATTRIB_HAS_SEGMENT_CS | ZYDIS_ATTRIB_HAS_SEGMENT_SS |
                                                    ZYDIS_ATTRIB_HAS_SEGMENT_DS | ZYDIS_ATTRIB_HAS_SEGMENT_ES;
  if (req.prefixes & kLegacySeg) {
    req.prefixes &= ~kLegacySeg;
    if (!(req.prefixes & (ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS)))
      req.prefixes &= ~ZYDIS_ATTRIB_HAS_SEGMENT;
  }
  for (ZyanU8 i = 0; i < d.zi.operand_count_visible; ++i) {
    const ZydisDecodedOperand& op = d.ops[i];
    if (op.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && op.imm.is_relative) {
      ZyanU64 abs = 0;
      if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.zi, &op, original, &abs)))
        return make_error("cannot compute branch target", original);
      req.operands[i].imm.u = abs;
      req.branch_type = ZYDIS_BRANCH_TYPE_NONE;
      req.branch_width = ZYDIS_BRANCH_WIDTH_32;  // rel8 forms grow to rel32: fixed size, full reach
    } else if (op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.base == ZYDIS_REGISTER_RIP) {
      ZyanU64 abs = 0;
      if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.zi, &op, original, &abs)))
        return make_error("cannot compute RIP-relative address", original);
      req.operands[i].mem.displacement = static_cast<ZyanI64>(abs);
    }
  }
  a.request(req, "relocated instruction");
  if (!a.ok()) return make_error(a.error(), original);
  return {};
}

bool relocatable(const DecodedInsn& d, uint64_t original, std::string* why) {
  auto no = [&](const char* r) {
    if (why) *why = r;
    return false;
  };
  switch (d.insn.flow) {
    case FlowKind::Call:
    case FlowKind::IndirectCall: return no("call");
    case FlowKind::Ret: return no("ret");
    case FlowKind::IndirectJmp: return no("indirect branch");
    case FlowKind::Syscall: return no("syscall");
    case FlowKind::Int: return no("int/trap");
    case FlowKind::Halt: return no("hlt/ud");
    default: break;
  }
  switch (d.zi.mnemonic) {
    case ZYDIS_MNEMONIC_XBEGIN:  // relative but not a branch; aborts restart at the fallback address
    case ZYDIS_MNEMONIC_JRCXZ:   // rel8-only branches cannot be widened
    case ZYDIS_MNEMONIC_JECXZ:
    case ZYDIS_MNEMONIC_JCXZ:
    case ZYDIS_MNEMONIC_LOOP:
    case ZYDIS_MNEMONIC_LOOPE:
    case ZYDIS_MNEMONIC_LOOPNE: return no("rel8-only / transactional branch");
    default: break;
  }
  for (ZyanU8 i = 0; i < d.zi.operand_count; ++i) {
    const ZydisDecodedOperand& op = d.ops[i];
    if (op.type == ZYDIS_OPERAND_TYPE_REGISTER && (op.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) &&
        gpr_index(op.reg.value) == 4)
      return no("writes RSP (guest unwind codes describe it at its original offset)");
  }
  Asm trial(original);
  if (!emit_relocated(trial, d, original)) return no("not re-encodable");
  return true;
}

}  // namespace vi::recomp::detail
