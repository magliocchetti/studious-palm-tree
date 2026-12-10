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
      rx_bytes_(std::exchange(o.rx_bytes_, 0)),
      sealed_(std::exchange(o.sealed_, false)) {}

ExecBuffer& ExecBuffer::operator=(ExecBuffer&& o) noexcept {
  if (this != &o) {
    release();
    base_ = std::exchange(o.base_, nullptr);
    capacity_ = std::exchange(o.capacity_, 0);
    used_ = std::exchange(o.used_, 0);
    rx_bytes_ = std::exchange(o.rx_bytes_, 0);
    sealed_ = std::exchange(o.sealed_, false);
  }
  return *this;
}

void ExecBuffer::release() {
  if (base_) VirtualFree(base_, 0, MEM_RELEASE);
  base_ = nullptr;
  capacity_ = used_ = rx_bytes_ = 0;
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

bool ExecBuffer::seal() { return seal_code(capacity_); }

bool ExecBuffer::seal_code(size_t exec_bytes) {
  if (!base_ || sealed_ || exec_bytes == 0) return false;
  SYSTEM_INFO si{};
  GetSystemInfo(&si);
  const size_t page = si.dwPageSize ? si.dwPageSize : 4096;
  size_t rx = (exec_bytes + page - 1) / page * page;
  if (rx > capacity_) rx = capacity_;
  DWORD old = 0;
  if (!VirtualProtect(base_, rx, PAGE_EXECUTE_READ, &old)) return false;
  FlushInstructionCache(GetCurrentProcess(), base_, rx);
  rx_bytes_ = rx;
  sealed_ = true;
  return true;
}

uint8_t* ExecBuffer::writable(size_t offset, size_t n) {
  if (!base_ || offset > capacity_ || n > capacity_ - offset) return nullptr;
  if (sealed_ && offset < rx_bytes_) return nullptr;
  return base_ + offset;
}

}  // namespace vi::recomp
