#include "fault_fixup.h"

#include <windows.h>

#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>

namespace vi::isa_bridge::detail {
namespace {

struct Entry {
  const void* owner;
  MxcsrWindow w;
};
using Snapshot = std::vector<Entry>;

// The handler only loads an immutable snapshot: it never waits on a lock that a writer could hold while allocating
// (an allocation failure there raises an exception, which would re-enter this handler on the same thread).
struct State {
  std::mutex writers;  // add/remove
  std::atomic<std::shared_ptr<const Snapshot>> windows{std::make_shared<const Snapshot>()};
  PVOID handle = nullptr;  // guarded by writers
};

State& state() {
  static State s;
  return s;
}

LONG CALLBACK handler(EXCEPTION_POINTERS* ep) {
  const CONTEXT* ctx = ep->ContextRecord;
  const std::shared_ptr<const Snapshot> windows = state().windows.load();
  for (const auto& e : *windows) {
    if (ctx->Rip >= e.w.begin && ctx->Rip < e.w.end) {
      // The slot is the replacement's own scratch at a fixed offset from the faulting RSP (constant in the window).
      _mm_setcsr(*reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(ctx->Rsp) + e.w.rsp_offset));
      break;
    }
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

bool add_mxcsr_windows(const void* owner, const std::vector<MxcsrWindow>& windows) {
  if (windows.empty()) return true;
  State& s = state();
  std::lock_guard lock(s.writers);
  auto next = std::make_shared<Snapshot>(*s.windows.load());
  for (const auto& w : windows) next->push_back({owner, w});
  if (!s.handle) s.handle = AddVectoredExceptionHandler(1, &handler);
  if (!s.handle) return false;
  s.windows.store(std::move(next));
  return true;
}

void remove_mxcsr_windows(const void* owner) {
  State& s = state();
  std::lock_guard lock(s.writers);
  const auto current = s.windows.load();
  if (std::none_of(current->begin(), current->end(), [&](const Entry& e) { return e.owner == owner; })) return;
  auto next = std::make_shared<Snapshot>(*current);
  std::erase_if(*next, [&](const Entry& e) { return e.owner == owner; });
  const bool empty = next->empty();
  s.windows.store(std::move(next));
  if (empty && s.handle) {
    RemoveVectoredExceptionHandler(s.handle);
    s.handle = nullptr;
  }
}

bool mxcsr_handler_installed() {
  State& s = state();
  std::lock_guard lock(s.writers);
  return s.handle != nullptr;
}

}  // namespace vi::isa_bridge::detail
