#include "vi/recomp/exec_buffer.h"

#include <windows.h>

#include <cstring>
#include <utility>

namespace vi::recomp {

ExecBuffer::ExecBuffer(size_t capacity) {
  if (capacity == 0) return;
  void* p = VirtualAlloc(nullptr, capacity, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (!p) return;
  base_ = static_cast<uint8_t*>(p);
  capacity_ = capacity;
}

ExecBuffer::~ExecBuffer() { release(); }

ExecBuffer::ExecBuffer(ExecBuffer&& o) noexcept
    : base_(std::exchange(o.base_, nullptr)),
      capacity_(std::exchange(o.capacity_, 0)),
      used_(std::exchange(o.used_, 0)),
      sealed_(std::exchange(o.sealed_, false)) {}

ExecBuffer& ExecBuffer::operator=(ExecBuffer&& o) noexcept {
  if (this != &o) {
    release();
    base_ = std::exchange(o.base_, nullptr);
    capacity_ = std::exchange(o.capacity_, 0);
    used_ = std::exchange(o.used_, 0);
    sealed_ = std::exchange(o.sealed_, false);
  }
  return *this;
}

void ExecBuffer::release() {
  if (base_) VirtualFree(base_, 0, MEM_RELEASE);
  base_ = nullptr;
  capacity_ = used_ = 0;
  sealed_ = false;
}

size_t ExecBuffer::append(std::span<const uint8_t> bytes, size_t align) {
  if (!base_ || sealed_ || align == 0) return SIZE_MAX;
  size_t off = (used_ + align - 1) / align * align;
  if (off > capacity_ || bytes.size() > capacity_ - off) return SIZE_MAX;
  // Pad alignment gaps with int3 so stray execution traps.
  std::memset(base_ + used_, 0xCC, off - used_);
  std::memcpy(base_ + off, bytes.data(), bytes.size());
  used_ = off + bytes.size();
  return off;
}

bool ExecBuffer::seal() {
  if (!base_ || sealed_) return false;
  DWORD old = 0;
  if (!VirtualProtect(base_, capacity_, PAGE_EXECUTE_READ, &old)) return false;
  FlushInstructionCache(GetCurrentProcess(), base_, capacity_);
  sealed_ = true;
  return true;
}

}  // namespace vi::recomp
