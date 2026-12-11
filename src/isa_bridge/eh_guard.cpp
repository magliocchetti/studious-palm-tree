// .pdata / .xdata parsing and the trampoline EH rules (see include/vi/isa_bridge/eh_guard.h).
#include "vi/isa_bridge/eh_guard.h"

#include <windows.h>

#include <Zydis/Zydis.h>

#include <algorithm>

#include "pe_dirs.h"
#include "unwind.h"
#include "vi/recomp/decoder.h"

namespace vi::isa_bridge {

using recomp::Image;
using recomp::PatchKind;
using recomp::PatchMethod;
using recomp::PatchSite;

namespace {

struct UnwindInfoHeader {
  uint8_t version = 0, flags = 0, prolog = 0, count = 0, frame_register = 0, frame_offset = 0;
  uint64_t trailer = 0;  // VA after the (even-padded) code array: handler RVA or chained RUNTIME_FUNCTION
};

bool read_unwind_info(const Image& img, uint64_t va, UnwindInfoHeader& h, std::vector<uint16_t>& codes,
                      std::string& why) {
  uint8_t b[4];
  if (!img.read(va, b, 4)) {
    why = "unreadable UNWIND_INFO";
    return false;
  }
  h.version = b[0] & 7;
  h.flags = b[0] >> 3;
  h.prolog = b[1];
  h.count = b[2];
  h.frame_register = b[3] & 0xF;
  h.frame_offset = b[3] >> 4;
  h.trailer = va + 4 + 2ull * ((h.count + 1u) & ~1u);
  if (h.version != 1) {
    why = "UNWIND_INFO version " + std::to_string(h.version) + " (only version 1 is re-emitted)";
    return false;
  }
  std::vector<uint16_t> own(h.count);
  if (h.count && !img.read(va + 4, own.data(), own.size() * 2)) {
    why = "unreadable unwind codes";
    return false;
  }
  for (size_t i = 0; i < own.size();) {
    const unsigned n = detail::unwind_code_slots(own[i]);
    if (n == 0 || i + n > own.size()) {
      why = "unsupported unwind operation " + std::to_string((own[i] >> 8) & 0xF);
      return false;
    }
    i += n;
  }
  codes.insert(codes.end(), own.begin(), own.end());
  return true;
}

// Name of the function a language handler RVA points at: the import behind a `jmp qword ptr [rip+disp]` thunk (how
// the linker reaches an imported __C_specific_handler), else an export/symbol name.
std::string handler_name(const Image& img, uint64_t va) {
  recomp::Decoder dec;
  recomp::DecodedInsn d;
  if (dec.decode_at(img, va, d) && d.zi.mnemonic == ZYDIS_MNEMONIC_JMP && d.zi.operand_count_visible == 1 &&
      d.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY && d.ops[0].mem.base == ZYDIS_REGISTER_RIP) {
    ZyanU64 slot = 0;
    if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&d.zi, &d.ops[0], va, &slot)))
      if (const recomp::Import* im = img.import_for_slot(slot)) return im->name;
  }
  return img.name_at(va);
}

void parse_entry(const Image& img, UnwindEntry& e, const RUNTIME_FUNCTION& rf, std::set<uint64_t>& targets) {
  const uint64_t base = img.image_base;
  if (rf.UnwindData & RUNTIME_FUNCTION_INDIRECT) {
    e.unsupported = "indirect .pdata entry";
    return;
  }
  UnwindInfoHeader h;
  if (!read_unwind_info(img, base + rf.UnwindData, h, e.codes, e.unsupported)) return;
  e.version = h.version;
  e.prolog_size = h.prolog;
  // Chained entries share the primary's frame register and handler (Microsoft Learn, "Chained unwind info
  // structures"); their codes are walked fragment first, then each parent in turn.
  for (int depth = 0; h.flags & UNW_FLAG_CHAININFO; ++depth) {
    RUNTIME_FUNCTION parent{};
    if (depth >= UNWIND_CHAIN_LIMIT || !img.read(h.trailer, &parent, sizeof parent)) {
      e.unsupported = "unreadable or too deep unwind chain";
      return;
    }
    if (parent.UnwindData & RUNTIME_FUNCTION_INDIRECT) {
      e.unsupported = "indirect chained entry";
      return;
    }
    e.primary_begin = base + parent.BeginAddress;
    if (!read_unwind_info(img, base + parent.UnwindData, h, e.codes, e.unsupported)) return;
  }
  e.frame_register = h.frame_register;
  e.frame_offset = h.frame_offset;
  if (!(h.flags & (UNW_FLAG_EHANDLER | UNW_FLAG_UHANDLER))) return;
  uint32_t handler_rva = 0;
  if (!img.read(h.trailer, &handler_rva, 4)) {
    e.handler = HandlerKind::Other;
    e.unsupported = "unreadable language handler";
    return;
  }
  e.handler_address = base + handler_rva;
  e.handler_name = handler_name(img, e.handler_address);
  if (e.handler_name != "__C_specific_handler") {
    e.handler = HandlerKind::Other;
    return;
  }
  e.handler = HandlerKind::CSpecific;
  uint32_t count = 0;
  constexpr uint32_t kMaxScopes = 1u << 16;
  if (!img.read(h.trailer + 4, &count, 4) || count > kMaxScopes) {
    e.handler = HandlerKind::Other;
    e.unsupported = "unreadable scope table";
    return;
  }
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t r[4];
    if (!img.read(h.trailer + 8 + 16ull * i, r, sizeof r)) {
      e.handler = HandlerKind::Other;
      e.unsupported = "truncated scope table";
      return;
    }
    // HandlerAddress 1 is the constant filter EXCEPTION_EXECUTE_HANDLER, not an address.
    ScopeRecord s{base + r[0], base + r[1], r[2] == EXCEPTION_EXECUTE_HANDLER ? 1 : base + r[2], r[3] ? base + r[3] : 0};
    if (s.handler > 1) targets.insert(s.handler);
    if (s.jump_target) targets.insert(s.jump_target);
    e.scopes.push_back(s);
  }
}

bool is_sse4a(PatchKind k) { return k == PatchKind::Extrq || k == PatchKind::Insertq; }

bool accesses_memory(const recomp::DecodedInsn& d) {
  for (ZyanU8 i = 0; i < d.zi.operand_count; ++i) {
    const ZydisDecodedOperand& op = d.ops[i];
    if (op.type == ZYDIS_OPERAND_TYPE_MEMORY && (op.mem.type == ZYDIS_MEMOP_TYPE_MEM || op.mem.type == ZYDIS_MEMOP_TYPE_VSIB))
      return true;
  }
  return false;
}

bool instruction_cannot_fault(const recomp::DecodedInsn& d) {
  if (accesses_memory(d)) return false;
  for (ZyanU8 i = 0; i < d.zi.operand_count; ++i)
    if (d.ops[i].type == ZYDIS_OPERAND_TYPE_REGISTER &&
        ZydisRegisterGetClass(d.ops[i].reg.value) == ZYDIS_REGCLASS_SEGMENT)
      return false;  // segment-register loads check the selector
  switch (d.zi.mnemonic) {
    case ZYDIS_MNEMONIC_DIV:
    case ZYDIS_MNEMONIC_IDIV: return false;  // #DE
    case ZYDIS_MNEMONIC_CBW:
    case ZYDIS_MNEMONIC_CWDE:
    case ZYDIS_MNEMONIC_CDQE:
    case ZYDIS_MNEMONIC_CWD:
    case ZYDIS_MNEMONIC_CDQ:
    case ZYDIS_MNEMONIC_CQO:
    case ZYDIS_MNEMONIC_CLC:
    case ZYDIS_MNEMONIC_STC:
    case ZYDIS_MNEMONIC_CMC: return true;
    default: break;
  }
  switch (d.zi.meta.category) {
    case ZYDIS_CATEGORY_BINARY:
    case ZYDIS_CATEGORY_LOGICAL:
    case ZYDIS_CATEGORY_LOGICAL_FP:
    case ZYDIS_CATEGORY_SHIFT:
    case ZYDIS_CATEGORY_ROTATE:
    case ZYDIS_CATEGORY_BITBYTE:
    case ZYDIS_CATEGORY_BMI1:
    case ZYDIS_CATEGORY_BMI2:
    case ZYDIS_CATEGORY_LZCNT:
    case ZYDIS_CATEGORY_CMOV:
    case ZYDIS_CATEGORY_SETCC:
    case ZYDIS_CATEGORY_COND_BR:
    case ZYDIS_CATEGORY_UNCOND_BR:
    case ZYDIS_CATEGORY_DATAXFER:
    case ZYDIS_CATEGORY_NOP:
    case ZYDIS_CATEGORY_WIDENOP: return true;
    default: return false;
  }
}

}  // namespace

recomp::Result<EhIndex> EhIndex::build(const Image& img) {
  EhIndex x;
  if (img.format != recomp::ImageFormat::Pe64) return recomp::make_error("EH index: not a PE32+ image");
  auto layout = detail::pe_layout(img.data);
  if (!layout) return recomp::make_error("EH index: unreadable PE headers");
  const IMAGE_DATA_DIRECTORY dir = detail::directory(*layout, IMAGE_DIRECTORY_ENTRY_EXCEPTION);
  const uint64_t n = dir.Size / sizeof(RUNTIME_FUNCTION);
  for (uint64_t i = 0; i < n; ++i) {
    RUNTIME_FUNCTION rf{};
    const uint64_t rec = img.image_base + dir.VirtualAddress + i * sizeof rf;
    if (!img.read(rec, &rf, sizeof rf)) return recomp::make_error("EH index: truncated .pdata", rec);
    if (rf.EndAddress <= rf.BeginAddress) continue;
    UnwindEntry e;
    e.begin = img.image_base + rf.BeginAddress;
    e.end = img.image_base + rf.EndAddress;
    e.record = rec;
    e.primary_begin = e.begin;
    parse_entry(img, e, rf, x.targets_);
    x.entries_.push_back(std::move(e));
  }
  std::sort(x.entries_.begin(), x.entries_.end(), [](const auto& a, const auto& b) { return a.begin < b.begin; });
  return x;
}

const UnwindEntry* EhIndex::entry_for(uint64_t va) const {
  auto it = std::upper_bound(entries_.begin(), entries_.end(), va, [](uint64_t v, const auto& e) { return v < e.begin; });
  if (it == entries_.begin()) return nullptr;
  --it;
  return va < it->end ? &*it : nullptr;
}

bool span_cannot_fault(const Image& img, const PatchSite& site) {
  recomp::Decoder dec;
  for (uint64_t a : site.moved) {
    recomp::DecodedInsn d;
    if (!dec.decode_at(img, a, d)) return false;
    if (a != site.address) {
      if (!instruction_cannot_fault(d)) return false;
      continue;
    }
    switch (site.kind) {
      case PatchKind::Rdtsc:
      case PatchKind::Rdtscp:
      case PatchKind::Cpuid:
      case PatchKind::Extrq:
      case PatchKind::Insertq: break;
      case PatchKind::Rcp:
      case PatchKind::Rsqrt:
        if (accesses_memory(d)) return false;
        break;
      default: return false;
    }
  }
  return true;
}

size_t apply_eh_guard(recomp::PatchPlan& plan, const Image& img, const EhIndex& eh, const recomp::PatchPolicy& policy) {
  size_t changed = 0;
  for (PatchSite& s : plan.sites) {
    if (s.method != PatchMethod::Trampoline) continue;
    std::string why;
    auto t = eh.eh_targets().upper_bound(s.span_begin);
    if (t != eh.eh_targets().end() && *t < s.span_end) {
      why = "SEH continuation/handler target " + recomp::hex_addr(*t) + " inside the span";
    } else if (const UnwindEntry* e = eh.entry_for(s.span_begin)) {
      const std::string fn = recomp::hex_addr(e->primary_begin);
      if (eh.entry_for(s.span_end - 1) != e) {
        why = "span crosses a function-table entry boundary";
      } else if (!e->unsupported.empty()) {
        why = "function " + fn + ": " + e->unsupported;
      } else if (s.span_begin < e->begin + e->prolog_size) {
        why = "span inside the prolog of " + fn;
      } else if (e->handler == HandlerKind::Other) {
        why = "function " + fn + " has a language handler other than __C_specific_handler (" +
              (e->handler_name.empty() ? recomp::hex_addr(e->handler_address) : e->handler_name) +
              "): its guarded ranges and continuation targets are not parsed";
      } else {
        for (const ScopeRecord& sc : e->scopes)
          if (s.span_begin < sc.end && sc.begin < s.span_end && !span_cannot_fault(img, s)) {
            why = "span overlaps the __try scope [" + recomp::hex_addr(sc.begin) + ", " + recomp::hex_addr(sc.end) +
                  ") and an instruction in it can fault (the trampoline frame would bypass the guest's handler)";
            break;
          }
      }
    }
    if (why.empty()) continue;
    ++changed;
    s.moved.clear();
    s.trampoline_bytes = 0;
    if (is_sse4a(s.kind) && policy.allow_veh_traps && !policy.guest_has_red_zone) {
      s.method = PatchMethod::VehTrap;
      s.span_begin = s.address;
      s.span_end = s.address + s.length;
      s.reason = "eh: " + why + "; emulated by sse4a::VehBridge";
    } else {
      s.method = PatchMethod::Refused;
      s.span_begin = s.span_end = 0;
      s.reason = "eh: " + why;
    }
  }
  return changed;
}

}  // namespace vi::isa_bridge
