// Trampoline unwind data: stack-depth runs, MXCSR windows, UNWIND_INFO for runs that hold a frame.
// UNWIND_INFO / UNWIND_CODE encodings: Microsoft Learn, "x64 exception handling".
#include "unwind.h"

#include <Zydis/Zydis.h>

#include "vi/recomp/decoder.h"

namespace vi::isa_bridge::detail {

namespace {

uint16_t code(uint8_t op, uint8_t info) { return static_cast<uint16_t>((op << 8) | (info << 12)); }  // offset 0

void push_u32(std::vector<uint16_t>& c, uint32_t v) {
  c.push_back(static_cast<uint16_t>(v & 0xFFFF));
  c.push_back(static_cast<uint16_t>(v >> 16));
}

// Shortest encoding of a fixed allocation (8..128: SMALL, ..512K-8: LARGE/0 scaled by 8, else LARGE/1 unscaled).
void push_alloc(std::vector<uint16_t>& c, uint32_t size) {
  if (size <= 128) {
    c.push_back(code(kAllocSmall, static_cast<uint8_t>(size / 8 - 1)));
  } else if (size <= 512 * 1024 - 8) {
    c.push_back(code(kAllocLarge, 0));
    c.push_back(static_cast<uint16_t>(size / 8));
  } else {
    c.push_back(code(kAllocLarge, 1));
    push_u32(c, size);
  }
}

bool writes_rsp(const recomp::DecodedInsn& d) {
  for (ZyanU8 i = 0; i < d.zi.operand_count; ++i) {
    const ZydisDecodedOperand& op = d.ops[i];
    if (op.type == ZYDIS_OPERAND_TYPE_REGISTER && (op.actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) &&
        (op.reg.value == ZYDIS_REGISTER_RSP || op.reg.value == ZYDIS_REGISTER_ESP || op.reg.value == ZYDIS_REGISTER_SP))
      return true;
  }
  return false;
}

bool rsp_mem(const ZydisDecodedOperand& op) {
  return op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.base == ZYDIS_REGISTER_RSP && op.mem.index == ZYDIS_REGISTER_NONE;
}

uint32_t depth_at(const std::vector<DepthRun>& runs, uint64_t a) {
  for (const auto& r : runs)
    if (a >= r.begin && a < r.end) return r.depth;
  return UINT32_MAX;
}

}  // namespace

Result<std::vector<DepthRun>> depth_runs(std::span<const uint8_t> code, uint64_t address) {
  recomp::Decoder dec;
  std::vector<DepthRun> runs;
  int64_t depth = 0;
  for (size_t off = 0; off < code.size();) {
    recomp::DecodedInsn d;
    const uint64_t at = address + off;
    if (!dec.decode_full(code.subspan(off), at, d)) return recomp::make_error("undecodable trampoline code", at);
    if (!runs.empty() && runs.back().depth == depth) runs.back().end = at + d.insn.length;
    else runs.push_back({at, at + d.insn.length, static_cast<uint32_t>(depth)});
    if (writes_rsp(d)) {
      if (d.zi.mnemonic == ZYDIS_MNEMONIC_LEA && d.ops[0].reg.value == ZYDIS_REGISTER_RSP && rsp_mem(d.ops[1]))
        depth -= d.ops[1].mem.disp.has_displacement ? d.ops[1].mem.disp.value : 0;
      else if (d.zi.mnemonic == ZYDIS_MNEMONIC_PUSHFQ)
        depth += 8;
      else if (d.zi.mnemonic == ZYDIS_MNEMONIC_POPFQ)
        depth -= 8;
      else
        return recomp::make_error("trampoline writes RSP outside its frame protocol", at);
      if (depth < 0) return recomp::make_error("trampoline releases more stack than it allocated", at);
    }
    off += d.insn.length;
  }
  if (depth != 0) return recomp::make_error("trampoline ends with a stack frame still allocated", address);
  return runs;
}

Result<std::optional<MxcsrWindow>> mxcsr_window(std::span<const uint8_t> code, uint64_t address,
                                                const std::vector<DepthRun>& runs) {
  recomp::Decoder dec;
  std::optional<int64_t> slot;  // guest MXCSR address relative to the RSP of the STMXCSR's depth
  uint32_t slot_depth = 0;
  uint64_t begin = 0;
  for (size_t off = 0; off < code.size();) {
    recomp::DecodedInsn d;
    const uint64_t at = address + off;
    if (!dec.decode_full(code.subspan(off), at, d)) return recomp::make_error("undecodable trampoline code", at);
    off += d.insn.length;
    const ZydisDecodedOperand& m = d.ops[0];
    if (d.zi.mnemonic == ZYDIS_MNEMONIC_STMXCSR && rsp_mem(m)) {
      slot = m.mem.disp.has_displacement ? m.mem.disp.value : 0;
      slot_depth = depth_at(runs, at);
    } else if (d.zi.mnemonic == ZYDIS_MNEMONIC_LDMXCSR && slot && m.type == ZYDIS_OPERAND_TYPE_MEMORY &&
               m.mem.base == ZYDIS_REGISTER_RIP) {
      begin = at + d.insn.length;
    } else if (d.zi.mnemonic == ZYDIS_MNEMONIC_LDMXCSR && begin && rsp_mem(m)) {
      const uint32_t wd = depth_at(runs, begin);
      for (uint64_t a = begin; a < at; ++a)
        if (depth_at(runs, a) != wd) return recomp::make_error("stack depth changes inside the MXCSR window", a);
      const int64_t rel = *slot + (static_cast<int64_t>(wd) - static_cast<int64_t>(slot_depth));
      if (rel < 0) return recomp::make_error("saved MXCSR below RSP", at);
      return std::optional<MxcsrWindow>(MxcsrWindow{begin, at, static_cast<uint32_t>(rel)});
    }
  }
  return std::optional<MxcsrWindow>{};
}

Result<std::vector<uint8_t>> frame_unwind_info(const UnwindEntry* guest, uint32_t depth) {
  if (depth == 0 || depth % 8 != 0) return recomp::make_error("frame depth must be a positive multiple of 8");
  std::vector<uint16_t> c;
  push_alloc(c, depth);
  const uint8_t fp = guest ? guest->frame_register : 0, fp_off = guest ? guest->frame_offset : 0;
  if (guest) {
    const auto& g = guest->codes;
    for (size_t i = 0; i < g.size();) {
      const uint8_t op = (g[i] >> 8) & 0xF, info = static_cast<uint8_t>(g[i] >> 12);
      const size_t n = unwind_code_slots(g[i]);
      if (n == 0 || i + n > g.size()) return recomp::make_error("unsupported guest unwind code");
      const bool save = op == kSaveNonvol || op == kSaveNonvolFar || op == kSaveXmm128 || op == kSaveXmm128Far;
      if (save && fp == 0) {
        const bool xmm = op == kSaveXmm128 || op == kSaveXmm128Far;
        const uint64_t off = (op == kSaveNonvol)   ? uint64_t{g[i + 1]} * 8
                             : (op == kSaveXmm128) ? uint64_t{g[i + 1]} * 16
                                                   : (uint64_t{g[i + 2]} << 16 | g[i + 1]);
        const uint64_t moved = off + depth;
        const uint64_t scale = xmm ? 16 : 8;
        if (moved > UINT32_MAX) return recomp::make_error("re-encoded save offset exceeds 32 bits");
        if (moved % scale == 0 && moved / scale <= 0xFFFF) {
          c.push_back(code(xmm ? kSaveXmm128 : kSaveNonvol, info));
          c.push_back(static_cast<uint16_t>(moved / scale));
        } else {
          c.push_back(code(xmm ? kSaveXmm128Far : kSaveNonvolFar, info));
          push_u32(c, static_cast<uint32_t>(moved));
        }
      } else {
        c.push_back(static_cast<uint16_t>(g[i] & 0xFF00));  // CodeOffset 0: applies everywhere
        for (size_t k = 1; k < n; ++k) c.push_back(g[i + k]);
      }
      i += n;
    }
  }
  if (c.size() > 255) return recomp::make_error("trampoline unwind codes exceed 255 slots");
  std::vector<uint8_t> out(4 + 2 * ((c.size() + 1) & ~size_t{1}), 0);
  out[0] = 1;  // Version 1, Flags 0
  out[1] = 0;  // SizeOfProlog
  out[2] = static_cast<uint8_t>(c.size());
  out[3] = static_cast<uint8_t>(fp | (fp_off << 4));
  for (size_t i = 0; i < c.size(); ++i) {
    out[4 + 2 * i] = static_cast<uint8_t>(c[i] & 0xFF);
    out[5 + 2 * i] = static_cast<uint8_t>(c[i] >> 8);
  }
  return out;
}

}  // namespace vi::isa_bridge::detail
