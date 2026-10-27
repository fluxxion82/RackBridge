#pragma once
#include <array>
#include <atomic>
#include <cstddef>

namespace rackbridge {

// Single-producer / single-consumer ring. Fixed storage, no allocation, no locks.
// N must be a power of two; usable capacity is N - 1. Exactly one thread may ever call push();
// exactly one (other) thread may call pop()/peek()/clear(). The plan assigns those threads per ring.
template <typename T, size_t N>
class SpscRing {
  static_assert((N & (N - 1)) == 0, "N must be a power of two");
public:
  bool push(const T& v) {
    const size_t h = head_.load(std::memory_order_relaxed);
    const size_t next = (h + 1) & (N - 1);
    if (next == tail_.load(std::memory_order_acquire)) return false;
    buf_[h] = v;
    head_.store(next, std::memory_order_release);
    return true;
  }
  bool pop(T& out) {
    const size_t t = tail_.load(std::memory_order_relaxed);
    if (t == head_.load(std::memory_order_acquire)) return false;
    out = buf_[t];
    tail_.store((t + 1) & (N - 1), std::memory_order_release);
    return true;
  }
  bool peek(T& out) const {
    const size_t t = tail_.load(std::memory_order_relaxed);
    if (t == head_.load(std::memory_order_acquire)) return false;
    out = buf_[t];
    return true;
  }
  // Consumer side only: drop everything queued so far.
  void clear() { tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release); }
  bool empty() const { return tail_.load(std::memory_order_acquire) == head_.load(std::memory_order_acquire); }
private:
  std::array<T, N> buf_{};
  alignas(64) std::atomic<size_t> head_{0};
  alignas(64) std::atomic<size_t> tail_{0};
};

}  // namespace rackbridge
