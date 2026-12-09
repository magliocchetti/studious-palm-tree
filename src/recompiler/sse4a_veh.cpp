// Vectored exception handler that emulates SSE4a EXTRQ / INSERTQ at registered sites.
#include <windows.h>

#include <Zydis/Zydis.h>

#include <algorithm>
#include <atomic>
#include <vector>

#include "vi/recomp/sse4a.h"

namespace vi::recomp::sse4a {
namespace {

struct Site {
  uintptr_t begin;
  size_t size;
};

struct State {
  SRWLOCK lock = SRWLOCK_INIT;
  std::vector<Site> sites;  // guarded by lock
  PVOID handle = nullptr;   // guarded by lock
  int refs = 0;             // guarded by lock
  std::atomic<uint64_t> emulated{0};
  std::atomic<uint64_t> declined{0};
};

State& state() {
  static State s;
  return s;
}

// Bytes available from `rip` to the end of its registered site (0 if not registered).
size_t site_bytes(uintptr_t rip) {
  State& s = state();
  AcquireSRWLockShared(&s.lock);
  size_t avail = 0;
  for (const auto& site : s.sites) {
    if (rip >= site.begin && rip - site.begin < site.size) {
      avail = site.size - (rip - site.begin);
      break;
    }
  }
  ReleaseSRWLockShared(&s.lock);
  return avail;
}

U128 load(const M128A& m) { return {m.Low, static_cast<uint64_t>(m.High)}; }
void store(M128A& m, U128 v) {
  m.Low = v.lo;
  m.High = static_cast<LONGLONG>(v.hi);
}

LONG CALLBACK handler(EXCEPTION_POINTERS* ep) {
  if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION) return EXCEPTION_CONTINUE_SEARCH;
  CONTEXT* ctx = ep->ContextRecord;
  const uintptr_t rip = static_cast<uintptr_t>(ctx->Rip);
  const size_t avail = site_bytes(rip);
  if (avail == 0) return EXCEPTION_CONTINUE_SEARCH;  // not ours
  State& s = state();
  // XMM state is only meaningful (and restored on continue) when CONTEXT_FLOATING_POINT is present.
  if ((ctx->ContextFlags & CONTEXT_FLOATING_POINT) != CONTEXT_FLOATING_POINT) {
    s.declined.fetch_add(1, std::memory_order_relaxed);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  ZydisDecoder dec;
  if (!ZYAN_SUCCESS(ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64))) {
    s.declined.fetch_add(1, std::memory_order_relaxed);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  ZydisDecodedInstruction zi;
  ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
  // The registered range is our own readable code, so reading min(avail, 15) bytes is in bounds.
  if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, reinterpret_cast<const void*>(rip),
                                           std::min<size_t>(avail, ZYDIS_MAX_INSTRUCTION_LENGTH), &zi, ops))) {
    s.declined.fetch_add(1, std::memory_order_relaxed);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  auto xmm = [&](const ZydisDecodedOperand& op) -> M128A* {
    if (op.type != ZYDIS_OPERAND_TYPE_REGISTER) return nullptr;
    if (op.reg.value < ZYDIS_REGISTER_XMM0 || op.reg.value > ZYDIS_REGISTER_XMM15) return nullptr;
    return &ctx->FltSave.XmmRegisters[op.reg.value - ZYDIS_REGISTER_XMM0];
  };
  // Immediate forms carry two raw imm bytes: imm[0] = field length, imm[1] = bit index (APM encoding order).
  const bool imm_form = zi.raw.imm[0].size == 8 && zi.raw.imm[1].size == 8;
  const unsigned len = static_cast<unsigned>(zi.raw.imm[0].value.u & 0xFF);
  const unsigned idx = static_cast<unsigned>(zi.raw.imm[1].value.u & 0xFF);
  M128A* dst = zi.operand_count_visible > 0 ? xmm(ops[0]) : nullptr;
  if (!dst) {
    s.declined.fetch_add(1, std::memory_order_relaxed);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  U128 result{};
  if (zi.mnemonic == ZYDIS_MNEMONIC_EXTRQ) {
    if (imm_form) {
      result = extrq(load(*dst), len, idx);
    } else {
      M128A* src = zi.operand_count_visible > 1 ? xmm(ops[1]) : nullptr;
      if (!src) {
        s.declined.fetch_add(1, std::memory_order_relaxed);
        return EXCEPTION_CONTINUE_SEARCH;
      }
      result = extrq_reg(load(*dst), load(*src));
    }
  } else if (zi.mnemonic == ZYDIS_MNEMONIC_INSERTQ) {
    M128A* src = zi.operand_count_visible > 1 ? xmm(ops[1]) : nullptr;
    if (!src) {
      s.declined.fetch_add(1, std::memory_order_relaxed);
      return EXCEPTION_CONTINUE_SEARCH;
    }
    result = imm_form ? insertq(load(*dst), load(*src), len, idx) : insertq_reg(load(*dst), load(*src));
  } else {
    s.declined.fetch_add(1, std::memory_order_relaxed);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  store(*dst, result);
  ctx->Rip += zi.length;
  s.emulated.fetch_add(1, std::memory_order_relaxed);
  return EXCEPTION_CONTINUE_EXECUTION;
}

}  // namespace

bool VehBridge::install() {
  State& s = state();
  AcquireSRWLockExclusive(&s.lock);
  bool ok = true;
  if (s.refs == 0) {
    s.handle = AddVectoredExceptionHandler(1, &handler);
    ok = s.handle != nullptr;
  }
  if (ok) ++s.refs;
  ReleaseSRWLockExclusive(&s.lock);
  return ok;
}

void VehBridge::uninstall() {
  State& s = state();
  AcquireSRWLockExclusive(&s.lock);
  if (s.refs > 0 && --s.refs == 0 && s.handle) {
    RemoveVectoredExceptionHandler(s.handle);
    s.handle = nullptr;
  }
  ReleaseSRWLockExclusive(&s.lock);
}

bool VehBridge::installed() {
  State& s = state();
  AcquireSRWLockShared(&s.lock);
  const bool r = s.handle != nullptr;
  ReleaseSRWLockShared(&s.lock);
  return r;
}

void VehBridge::register_site(const void* begin, size_t size) {
  State& s = state();
  AcquireSRWLockExclusive(&s.lock);
  s.sites.push_back({reinterpret_cast<uintptr_t>(begin), size});
  ReleaseSRWLockExclusive(&s.lock);
}

void VehBridge::unregister_site(const void* begin) {
  State& s = state();
  AcquireSRWLockExclusive(&s.lock);
  std::erase_if(s.sites, [&](const Site& x) { return x.begin == reinterpret_cast<uintptr_t>(begin); });
  ReleaseSRWLockExclusive(&s.lock);
}

uint64_t VehBridge::emulated_count() { return state().emulated.load(std::memory_order_relaxed); }
uint64_t VehBridge::declined_count() { return state().declined.load(std::memory_order_relaxed); }

}  // namespace vi::recomp::sse4a
