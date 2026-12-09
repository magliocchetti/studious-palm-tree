#pragma once
// RAII W^X executable buffer: code is appended while the pages are PAGE_READWRITE, then seal() flips
// them to PAGE_EXECUTE_READ and flushes the instruction cache. Used for trampolines, the SSE4a VEH
// demo and native-semantics probes in tests.
#include <cstddef>
#include <cstdint>
#include <span>

namespace vi::recomp {

class ExecBuffer {
 public:
  ExecBuffer() = default;
  explicit ExecBuffer(size_t capacity);
  ~ExecBuffer();
  ExecBuffer(ExecBuffer&& o) noexcept;
  ExecBuffer& operator=(ExecBuffer&& o) noexcept;
  ExecBuffer(const ExecBuffer&) = delete;
  ExecBuffer& operator=(const ExecBuffer&) = delete;

  bool valid() const { return base_ != nullptr; }
  bool sealed() const { return sealed_; }
  size_t size() const { return used_; }
  size_t capacity() const { return capacity_; }
  const uint8_t* data() const { return base_; }

  // Appends bytes (aligned to `align`); returns the offset or SIZE_MAX if full / already sealed.
  size_t append(std::span<const uint8_t> bytes, size_t align = 16);
  bool seal();

  template <class Fn>
  Fn fn(size_t offset) const {
    return reinterpret_cast<Fn>(const_cast<uint8_t*>(base_) + offset);
  }

 private:
  void release();
  uint8_t* base_ = nullptr;
  size_t capacity_ = 0;
  size_t used_ = 0;
  bool sealed_ = false;
};

}  // namespace vi::recomp
