// Memory semantics: scalar loads (SMEM), global loads / stores / atomics (FLAT GLOBAL segment), LDS and the
// LDS-hardware lane permute (DS), cache control (MUBUF). Page numbers are the printed pages of the RDNA2 ISA
// reference guide (docs/vendor/amd_rdna2_isa.pdf). Addresses are computed explicitly in the IR; multi-dword accesses
// become one 4-byte access per dword at consecutive addresses.
#include "semantics_internal.h"

namespace vi::gpu_xlat::ir::sem {

namespace {

using isa::FieldId;
constexpr Type I32 = Type::I32;
constexpr Type I64 = Type::I64;

const Operand* by_field(const Instruction& inst, FieldId f) {
  for (size_t i = 0; i < inst.nops; ++i) {
    if (inst.ops[i].field == f && !inst.ops[i].implicit) return &inst.ops[i];
  }
  return nullptr;
}

const Operand& need(Lowering& l, const Instruction& inst, FieldId f) {
  static const Operand kNone{};
  const Operand* o = by_field(inst, f);
  if (o == nullptr) l.fail("missing memory operand");
  return o != nullptr ? *o : kNone;
}

// Dword k of a register-tuple operand.
Operand part(const Operand& o, unsigned k) {
  Operand p = o;
  p.index = static_cast<uint16_t>(o.index + k);
  p.dwords = 1;
  return p;
}

// NULL (code 125, ISA guide §5.2 p.32) disables SADDR / SOFFSET.
bool is_null(const Operand& o) { return o.kind == OperandKind::Special && o.index == 125; }

ValueId add64(Lowering& l, ValueId a, int64_t offset) {
  return offset == 0 ? a : op2(l, Op::Add, I64, a, c64(l, static_cast<uint64_t>(offset)));
}

// S_LOAD: ADDR = SGPR[SBASE] + inst_offset + {SGPR[SOFFSET] or zero}; OFFSET is a 21-bit signed byte offset,
// SOFFSET an unsigned byte offset disabled by NULL (§7.2.1 p.52, §13.2.1 Table 73 p.246).
void s_load(Lowering& l, const Instruction& inst) {
  const Operand& sdata = need(l, inst, FieldId::SDATA);
  const Operand& soffset = need(l, inst, FieldId::SOFFSET);
  ValueId addr = add64(l, src_u64(l, inst, need(l, inst, FieldId::SBASE)), sext(field(l, inst, FieldId::OFFSET), 21));
  if (!is_null(soffset)) addr = op2(l, Op::Add, I64, addr, op1(l, Op::ZExt, I64, src_u32(l, inst, soffset)));
  for (unsigned k = 0; k < sdata.dwords; ++k) {
    const ValueId v = l.emit(Op::LoadScalar, I32, {add64(l, addr, 4 * k)}, 0, 4);
    write_sdst(l, part(sdata, k), v);
  }
}

// GLOBAL: Memory_addr = VGPR-address + offset, or SGPR-address + VGPR-offset (32-bit) + offset; OFFSET is a 12-bit
// signed byte offset; SADDR NULL selects the first form (§9.4 p.87, §13.8.1 Table 102 p.279-280). LDS=1 transfers
// to LDS instead of VGPRs and is refused.
ValueId global_address(Lowering& l, const Instruction& inst) {
  if (field(l, inst, FieldId::LDS) != 0) l.fail("LDS=1 (memory-to-LDS transfer) is not supported");
  const Operand& addr = need(l, inst, FieldId::ADDR);
  const Operand& saddr = need(l, inst, FieldId::SADDR);
  const int64_t offset = sext(field(l, inst, FieldId::OFFSET), 12);
  ValueId base;
  if (is_null(saddr)) {
    base = src_u64(l, inst, addr);
  } else {
    base = op2(l, Op::Add, I64, src_u64(l, inst, saddr), op1(l, Op::ZExt, I64, src_u32(l, inst, addr)));
  }
  return add64(l, base, offset);
}

void global_load(Lowering& l, const Instruction& inst) {
  const Operand& vdst = need(l, inst, FieldId::VDST);
  const ValueId addr = global_address(l, inst);
  for (unsigned k = 0; k < vdst.dwords; ++k) {
    const ValueId v = l.emit(Op::LoadGlobal, I32, {add64(l, addr, 4 * k), exec(l)}, 0, 4);
    write_vdst(l, inst, part(vdst, k), v);
  }
}

// kBytes 2: GLOBAL_STORE_SHORT stores DATA[15:0]; 4: one dword per DATA register.
template <uint32_t kBytes>
void global_store(Lowering& l, const Instruction& inst) {
  const Operand& data = need(l, inst, FieldId::DATA);
  const ValueId addr = global_address(l, inst);
  const unsigned n = kBytes == 4 ? data.dwords : 1;
  for (unsigned k = 0; k < n; ++k) {
    const ValueId v = src_u32(l, inst, part(data, k));
    l.emit(Op::StoreGlobal, Type::None, {add64(l, addr, 4 * k), v, exec(l)}, 0, kBytes);
  }
}

// MEM[ADDR] += DATA, returning the pre-op value to VDST only when GLC = 1 (§9.1 p.83; the decoder drops VDST
// otherwise).
void global_atomic_add(Lowering& l, const Instruction& inst) {
  const ValueId addr = global_address(l, inst);
  const ValueId old =
      l.emit(Op::AtomicAddGlobal, I32, {addr, src_u32(l, inst, need(l, inst, FieldId::DATA)), exec(l)}, 0, 4);
  if (const Operand* vdst = by_field(inst, FieldId::VDST); vdst != nullptr && vdst->output) {
    write_vdst(l, inst, *vdst, old);
  }
}

// LDS_Addr = LDS_BASE + VGPR[ADDR] + {OFFSET1, OFFSET0} (§10.4 p.95). GDS=1 addresses the global data share and is
// refused.
ValueId lds_address(Lowering& l, const Instruction& inst) {
  if (field(l, inst, FieldId::GDS) != 0) l.fail("GDS is not supported");
  const uint64_t offset = field(l, inst, FieldId::OFFSET1) << 8 | field(l, inst, FieldId::OFFSET0);
  const ValueId a = src_u32(l, inst, need(l, inst, FieldId::ADDR));
  return offset == 0 ? a : op2(l, Op::Add, I32, a, c32(l, static_cast<uint32_t>(offset)));
}

void ds_read_b32(Lowering& l, const Instruction& inst) {
  const ValueId addr = lds_address(l, inst);
  write_vdst(l, inst, need(l, inst, FieldId::VDST), l.emit(Op::LoadLds, I32, {addr, exec(l)}, 0, 4));
}

void ds_write_b32(Lowering& l, const Instruction& inst) {
  const ValueId addr = lds_address(l, inst);
  l.emit(Op::StoreLds, Type::None, {addr, src_u32(l, inst, need(l, inst, FieldId::DATA0)), exec(l)}, 0, 4);
}

// src_lane = ((VGPR[ADDR] + OFFSET) / 4) mod 32 in wave32; inactive source lanes read 0; only active lanes are
// written (§12.13 p.206, §10.4.4 p.96: "have the 'offset0' field added to them"). OFFSET1 is refused rather than
// guessed.
void ds_bpermute_b32(Lowering& l, const Instruction& inst) {
  if (field(l, inst, FieldId::GDS) != 0 || field(l, inst, FieldId::OFFSET1) != 0) {
    l.fail("DS_BPERMUTE_B32 with GDS or OFFSET1 is not supported");
  }
  const uint64_t offset = field(l, inst, FieldId::OFFSET0);
  ValueId index = src_u32(l, inst, need(l, inst, FieldId::ADDR));
  if (offset != 0) index = op2(l, Op::Add, I32, index, c32(l, static_cast<uint32_t>(offset)));
  const ValueId data = src_u32(l, inst, need(l, inst, FieldId::DATA0));
  write_vdst(l, inst, need(l, inst, FieldId::VDST), l.emit(Op::Bpermute, I32, {index, data, exec(l)}));
}

void cache_control(Lowering&, const Instruction&) {}

const Semantics kTable[] = {
    {"BUFFER_GL0_INV",
     "§12.14 MUBUF Instructions, p.215: invalidates the GL0 cache; IR memory has no caches, so no effect",
     cache_control},
    {"DS_BPERMUTE_B32", "§12.13 LDS & GDS Instructions, p.206 + §10.4.4 p.96: backward lane permute", ds_bpermute_b32},
    {"DS_READ_B32", "§12.13 LDS & GDS Instructions, p.195: RETURN_DATA = MEM[ADDR]", ds_read_b32},
    {"DS_WRITE_B32", "§12.13 LDS & GDS Instructions, p.189: MEM[ADDR] = DATA", ds_write_b32},
    {"GLOBAL_ATOMIC_ADD", "§12.18 FLAT, Scratch and Global Instructions, p.231: MEM[ADDR] += DATA", global_atomic_add},
    {"GLOBAL_LOAD_DWORD", "§12.18 FLAT, Scratch and Global Instructions, p.230: 1 dword load", global_load},
    {"GLOBAL_LOAD_DWORDX2", "§12.18 FLAT, Scratch and Global Instructions, p.230: 2 dword load", global_load},
    {"GLOBAL_STORE_DWORD", "§12.18 FLAT, Scratch and Global Instructions, p.230: 1 dword store", global_store<4>},
    {"GLOBAL_STORE_DWORDX2", "§12.18 FLAT, Scratch and Global Instructions, p.230: 2 dword store", global_store<4>},
    {"GLOBAL_STORE_DWORDX4", "§12.18 FLAT, Scratch and Global Instructions, p.230: 4 dword store", global_store<4>},
    {"GLOBAL_STORE_SHORT", "§12.18 FLAT, Scratch and Global Instructions, p.230: store DATA[15:0]", global_store<2>},
    {"S_LOAD_DWORD", "§12.6 SMEM Instructions, p.130 + §7.2.1 p.52: 1 dword scalar load", s_load},
    {"S_LOAD_DWORDX2", "§12.6 SMEM Instructions, p.130 + §7.2.1 p.52: 2 dword scalar load", s_load},
    {"S_LOAD_DWORDX4", "§12.6 SMEM Instructions, p.130 + §7.2.1 p.52: 4 dword scalar load", s_load},
    {"S_LOAD_DWORDX8", "§12.6 SMEM Instructions, p.130 + §7.2.1 p.52: 8 dword scalar load", s_load},
};

}  // namespace

std::span<const Semantics> memory_semantics() { return kTable; }

}  // namespace vi::gpu_xlat::ir::sem
