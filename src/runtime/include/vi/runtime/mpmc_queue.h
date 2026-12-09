#pragma once
// Bounded lock-free multi-producer / multi-consumer FIFO queue (Dmitry Vyukov's array-based design).
//
// Each cell carries a sequence number that encodes whose turn it is:
//   seq == pos          -> the cell is free for the producer that claims ticket `pos`
//   seq == pos + 1      -> the cell holds the value written by ticket `pos` and is ready for its consumer
//   seq == pos + cap    -> the consumer released it; free for the producer of the next lap
//
// Memory ordering:
//   * enqueue_pos_/dequeue_pos_ are only ticket dispensers: relaxed loads + relaxed CAS suffice because the
//     ownership hand-off of the payload is carried entirely by the per-cell `seq`.
//   * Producer: reads seq with ACQUIRE (pairs with the consumer's RELEASE store that freed the cell, so the
//     consumer's read of the old payload happens-before our overwrite), writes the payload, then publishes it with a
//     RELEASE store of seq = pos + 1.
//   * Consumer: reads seq with ACQUIRE (pairs with that RELEASE, so the payload write is visible), copies the payload
//     out, then hands the cell back with a RELEASE store of seq = pos + capacity.
// The queue is lock-free but not wait-free: a producer preempted between its CAS and its seq store delays consumers
// of that one slot (they see "empty"), which is the standard trade-off of this design.
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace vi::runtime {

inline constexpr size_t kCacheLine = 64;

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)  // structure padded due to alignment specifier (intentional cache-line isolation)
#endif

template <class T>
class MpmcQueue {
  static_assert(std::is_trivially_copyable_v<T>, "MpmcQueue payloads are copied by value between threads");

 public:
  explicit MpmcQueue(size_t capacity) {
    if (capacity < 2 || !std::has_single_bit(capacity)) throw std::invalid_argument("MpmcQueue capacity must be a power of two >= 2");
    mask_ = capacity - 1;
    cells_ = std::make_unique<Cell[]>(capacity);
    for (size_t i = 0; i < capacity; ++i) cells_[i].seq.store(i, std::memory_order_relaxed);
  }
  MpmcQueue(const MpmcQueue&) = delete;
  MpmcQueue& operator=(const MpmcQueue&) = delete;

  bool try_push(const T& v) {
    size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
    for (;;) {
      Cell& c = cells_[pos & mask_];
      const size_t seq = c.seq.load(std::memory_order_acquire);
      const intptr_t dif = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos);
      if (dif == 0) {
        if (enqueue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
          c.value = v;
          c.seq.store(pos + 1, std::memory_order_release);
          return true;
        }
        // CAS failure reloaded `pos`; retry.
      } else if (dif < 0) {
        return false;  // the cell still holds last lap's value: full
      } else {
        pos = enqueue_pos_.load(std::memory_order_relaxed);  // another producer took this ticket
      }
    }
  }

  bool try_pop(T& out) {
    size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
    for (;;) {
      Cell& c = cells_[pos & mask_];
      const size_t seq = c.seq.load(std::memory_order_acquire);
      const intptr_t dif = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos + 1);
      if (dif == 0) {
        if (dequeue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
          out = c.value;
          c.seq.store(pos + mask_ + 1, std::memory_order_release);
          return true;
        }
      } else if (dif < 0) {
        return false;  // empty (or the producer of this slot has not published yet)
      } else {
        pos = dequeue_pos_.load(std::memory_order_relaxed);
      }
    }
  }

  // Racy snapshot, for heuristics only.
  size_t approx_size() const {
    const size_t e = enqueue_pos_.load(std::memory_order_relaxed);
    const size_t d = dequeue_pos_.load(std::memory_order_relaxed);
    return e >= d ? e - d : 0;
  }
  bool approx_empty() const { return approx_size() == 0; }
  size_t capacity() const { return mask_ + 1; }

 private:
  // One cell per cache line so neighbouring producers/consumers do not false-share.
  struct alignas(kCacheLine) Cell {
    std::atomic<size_t> seq{0};
    T value{};
  };
  std::unique_ptr<Cell[]> cells_;
  size_t mask_ = 0;
  alignas(kCacheLine) std::atomic<size_t> enqueue_pos_{0};
  alignas(kCacheLine) std::atomic<size_t> dequeue_pos_{0};
};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

}  // namespace vi::runtime
