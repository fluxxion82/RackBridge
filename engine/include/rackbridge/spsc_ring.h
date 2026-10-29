#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace rackbridge {

// Destructive-interference size; Apple Silicon reports 128. Not std::hardware_destructive_interference_size:
// Apple clang reports 256 and it varies between compilers.
inline constexpr size_t kCacheLine = 128;

// Single-producer / single-consumer ring. Fixed storage, no allocation, no locks.
// N must be a power of two; usable capacity is N - 1.
// At most one producer and one consumer at a time. A role may move to another thread only across a
// happens-before edge (an acquire/release handoff, as the bridge does when a slot is retired).
// clear() is consumer-side: it is safe while the producer runs and drops only what it observes, so an
// element pushed concurrently may remain. empty() is a snapshot, callable from either side.
template <typename T, size_t N>
class SpscRing {
  static_assert(N >= 2, "N must be at least 2: usable capacity is N - 1");
  static_assert((N & (N - 1)) == 0, "N must be a power of two");
  static_assert(std::is_trivially_copyable_v<T>, "SpscRing items are copied on real-time threads");
  static_assert(std::atomic<size_t>::is_always_lock_free, "SpscRing needs lock-free indices");
public:
  static constexpr size_t kCapacity = N - 1;   // usable capacity
  // Producer side only: a conservative snapshot. Until this producer pushes, consumer pops/clear can
  // only increase the available space, so a batch of this size is guaranteed to fit.
  size_t freeSpace() const {
    const size_t h = head_.load(std::memory_order_relaxed);
    const size_t t = tail_.load(std::memory_order_acquire);
    return (t - h - 1) & (N - 1);
  }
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
  // Consumer side: drop everything observed so far (see the contract above).
  void clear() { tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release); }
  bool empty() const { return tail_.load(std::memory_order_acquire) == head_.load(std::memory_order_acquire); }
private:
  std::array<T, N> buf_{};
  alignas(kCacheLine) std::atomic<size_t> head_{0};
  alignas(kCacheLine) std::atomic<size_t> tail_{0};
};

}  // namespace rackbridge
